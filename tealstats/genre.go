package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"sort"
	"strings"
	"sync"
	"time"
)

// -----------------------------------------------------------------------------
// Genre metadata
//
// Genres are looked up once per track (with album and artist fallbacks) and
// stored in the JSON data cache. Jellyfin is the primary source: we download
// its Audio/MusicAlbum/MusicArtist items once and match names locally. When no
// Jellyfin genre is available, online runs fall back to TheAudioDB and iTunes
// metadata. Offline runs use only the cached answers.
// -----------------------------------------------------------------------------

const (
	genreRetryAfter       = 7 * 24 * time.Hour
	genreFallbackWorkers  = 16
	genreJellyfinPageSize = 1000
)

// GenreRecord is one cached set of genre labels for a track, album, or artist.
type GenreRecord struct {
	Name      string    `json:"name,omitempty"`
	Genres    []string  `json:"genres,omitempty"`
	Source    string    `json:"source,omitempty"`
	SourceID  string    `json:"sourceId,omitempty"`
	Missing   bool      `json:"missing,omitempty"`
	CheckedAt time.Time `json:"checkedAt,omitempty"`
}

// GenreCache stores genre answers by the same deterministic IDs used for the
// artist, album, and track records in cache.json.
type GenreCache struct {
	Artists map[string]*GenreRecord `json:"artists,omitempty"`
	Albums  map[string]*GenreRecord `json:"albums,omitempty"`
	Tracks  map[string]*GenreRecord `json:"tracks,omitempty"`
}

type genreConfig struct {
	JellyfinURL string
	JellyfinKey string
	AudioDBKey  string
	Offline     bool
	Refresh     bool
	Quiet       bool
	RetryAfter  time.Duration
	gate        *genreProviderGate
}

type genreProviderGate struct {
	mu    sync.Mutex
	until map[string]time.Time
}

func newGenreProviderGate() *genreProviderGate {
	return &genreProviderGate{until: map[string]time.Time{}}
}

func (g *genreProviderGate) blocked(provider string) time.Duration {
	g.mu.Lock()
	defer g.mu.Unlock()
	now := time.Now()
	if until := g.until[provider]; until.After(now) {
		return until.Sub(now)
	}
	return 0
}

func (g *genreProviderGate) cooldown(provider string, delay time.Duration) {
	if g == nil || delay <= 0 {
		return
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	until := time.Now().Add(delay)
	if until.After(g.until[provider]) {
		g.until[provider] = until
	}
}

type genreResult struct {
	Entries    *GenreCache
	Total      int
	Cached     int
	Jellyfin   int
	Fallback   int
	Missing    int
	Unresolved int
}

type genreTrack struct {
	TrackID   string
	AlbumID   string
	ArtistIDs []string
	Key       string
	AlbumKey  string
	Name      string
	Artist    string
	ArtistID  string
	Album     string
	Release   string
	Plays     int
}

func newGenreCache() *GenreCache {
	return &GenreCache{
		Artists: map[string]*GenreRecord{},
		Albums:  map[string]*GenreRecord{},
		Tracks:  map[string]*GenreRecord{},
	}
}

func normalizeGenreCache(c *GenreCache) *GenreCache {
	if c == nil {
		return newGenreCache()
	}
	if c.Artists == nil {
		c.Artists = map[string]*GenreRecord{}
	}
	if c.Albums == nil {
		c.Albums = map[string]*GenreRecord{}
	}
	if c.Tracks == nil {
		c.Tracks = map[string]*GenreRecord{}
	}
	return c
}

func cloneGenreCache(c *GenreCache) *GenreCache {
	out := newGenreCache()
	if c == nil {
		return out
	}
	cloneMap := func(dst, src map[string]*GenreRecord) {
		for key, rec := range src {
			if rec == nil {
				continue
			}
			cp := *rec
			if rec.Genres != nil {
				cp.Genres = append([]string(nil), rec.Genres...)
			}
			dst[key] = &cp
		}
	}
	cloneMap(out.Artists, c.Artists)
	cloneMap(out.Albums, c.Albums)
	cloneMap(out.Tracks, c.Tracks)
	return out
}

// GenresFor returns the first available non-empty genre list for a track,
// preferring track-level metadata, then album, then artist.
func (c *GenreCache) GenresFor(trackID, albumID string, artistIDs ...string) (genres []string, source string, sourceID string) {
	if c == nil {
		return nil, "", ""
	}
	pick := func(rec *GenreRecord) bool {
		if rec == nil || len(rec.Genres) == 0 {
			return false
		}
		genres = append([]string(nil), rec.Genres...)
		source = rec.Source
		sourceID = rec.SourceID
		return true
	}
	if pick(c.Tracks[trackID]) {
		return genres, source, sourceID
	}
	if pick(c.Albums[albumID]) {
		return genres, source, sourceID
	}
	for _, id := range artistIDs {
		if pick(c.Artists[id]) {
			return genres, source, sourceID
		}
	}
	return nil, "", ""
}

func cleanGenreList(in []string) []string {
	seen := map[string]struct{}{}
	var out []string
	for _, raw := range in {
		// Some providers return a whole style path in one string. Keep slashes
		// such as "R&B/Soul"; only trim whitespace and collapse empties.
		label := cleanSpace(raw)
		if label == "" {
			continue
		}
		key := strings.ToLower(label)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, label)
	}
	return out
}

func genreRecordFresh(rec *GenreRecord, refresh bool, retry time.Duration) bool {
	if rec == nil || refresh {
		return false
	}
	if len(rec.Genres) > 0 {
		return true
	}
	if rec.Missing && (rec.CheckedAt.IsZero() || time.Since(rec.CheckedAt) < retry) {
		return true
	}
	return false
}

func genreArtistIDs(names []string, fallback string) []string {
	ids := make([]string, 0, len(names)+1)
	seen := map[string]struct{}{}
	for _, name := range names {
		if strings.TrimSpace(name) == "" {
			continue
		}
		id := artistCacheID(name)
		if _, ok := seen[id]; ok {
			continue
		}
		seen[id] = struct{}{}
		ids = append(ids, id)
	}
	if len(ids) == 0 && strings.TrimSpace(fallback) != "" {
		ids = append(ids, artistCacheID(fallback))
	}
	return ids
}

func collectGenreTracks(plays []Play) []genreTrack {
	byKey := map[string]*genreTrack{}
	for _, p := range plays {
		if p.TrackKey == "" {
			continue
		}
		tr := byKey[p.TrackKey]
		if tr == nil {
			artist := p.ArtistCredit
			if len(p.ArtistNames) > 0 && strings.TrimSpace(p.ArtistNames[0]) != "" {
				artist = p.ArtistNames[0]
			}
			artistIDs := genreArtistIDs(p.ArtistNames, artist)
			release := strings.TrimSpace(p.Release)
			album := strings.TrimSpace(p.Album)
			if album == "" {
				album = release
			}
			tr = &genreTrack{
				TrackID:   trackCacheID(p.TrackKey),
				AlbumID:   albumCacheID(p.AlbumKey),
				ArtistIDs: artistIDs,
				Key:       p.TrackKey,
				AlbumKey:  p.AlbumKey,
				Name:      p.Track,
				Artist:    artist,
				ArtistID:  artistIDs[0],
				Album:     album,
				Release:   release,
			}
			byKey[p.TrackKey] = tr
		}
		tr.Plays++
	}
	out := make([]genreTrack, 0, len(byKey))
	for _, tr := range byKey {
		out = append(out, *tr)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		if out[i].Name != out[j].Name {
			return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name)
		}
		return out[i].Artist < out[j].Artist
	})
	return out
}

func resolveGenres(ctx context.Context, hc *httpClient, cfg genreConfig, plays []Play, cached *GenreCache) (genreResult, error) {
	if cfg.RetryAfter <= 0 {
		cfg.RetryAfter = genreRetryAfter
	}
	if cfg.gate == nil {
		cfg.gate = newGenreProviderGate()
	}
	result := genreResult{Entries: cloneGenreCache(cached)}
	tracks := collectGenreTracks(plays)
	result.Total = len(tracks)
	if len(tracks) == 0 {
		return result, nil
	}
	if cfg.Offline {
		for _, tr := range tracks {
			if g, _, _ := result.Entries.GenresFor(tr.TrackID, tr.AlbumID, tr.ArtistIDs...); len(g) > 0 {
				result.Cached++
			} else {
				result.Missing++
			}
		}
		return result, nil
	}

	now := time.Now()
	// Resolve anything already answerable from cached album/artist data first,
	// then collect tracks that actually need a network lookup.
	var needs []genreTrack
	for _, tr := range tracks {
		rec := result.Entries.Tracks[tr.TrackID]
		if genreRecordFresh(rec, cfg.Refresh, cfg.RetryAfter) {
			if len(rec.Genres) > 0 {
				result.Cached++
			} else {
				result.Missing++
			}
			continue
		}
		if !cfg.Refresh {
			if g, source, sourceID := result.Entries.GenresFor("", tr.AlbumID, tr.ArtistIDs...); len(g) > 0 {
				result.Entries.Tracks[tr.TrackID] = &GenreRecord{
					Name:      tr.Name,
					Genres:    g,
					Source:    source,
					SourceID:  sourceID,
					CheckedAt: now,
				}
				result.Cached++
				continue
			}
		}
		needs = append(needs, tr)
	}
	if len(needs) == 0 {
		return result, nil
	}

	// 1. Jellyfin library. Fetch the relevant item types once and match
	// locally; this is much faster than one search request per track.
	var lib *jellyfinGenreLibrary
	if strings.TrimSpace(cfg.JellyfinURL) != "" && strings.TrimSpace(cfg.JellyfinKey) != "" {
		var err error
		lib, err = fetchJellyfinGenreLibrary(ctx, hc, cfg)
		if err != nil {
			if !cfg.Quiet {
				fmt.Fprintf(os.Stderr, "genres: Jellyfin library: %v\n", err)
			}
			lib = nil
		}
	}
	var unresolved []genreTrack
	if lib != nil {
		for _, tr := range needs {
			if ctx.Err() != nil {
				break
			}
			rec, parent, parentKind := lib.match(tr, now)
			if rec != nil && len(rec.Genres) > 0 {
				result.Entries.Tracks[tr.TrackID] = rec
				switch parentKind {
				case "album":
					result.Entries.Albums[tr.AlbumID] = parent
				case "artist":
					result.Entries.Artists[tr.ArtistID] = parent
				}
				result.Jellyfin++
				continue
			}
			unresolved = append(unresolved, tr)
		}
	} else {
		unresolved = needs
	}

	// 2. External metadata fallback, grouped by artist and then album so each
	// entity is looked up at most once per run.
	if len(unresolved) > 0 {
		artistTasks := map[string]genreTrack{}
		for _, tr := range unresolved {
			rec := result.Entries.Artists[tr.ArtistID]
			if genreRecordFresh(rec, cfg.Refresh, cfg.RetryAfter) {
				continue
			}
			if _, ok := artistTasks[tr.ArtistID]; !ok {
				artistTasks[tr.ArtistID] = tr
			}
		}
		if len(artistTasks) > 0 {
			runGenreLookups(ctx, cfg, artistTasks, func(tr genreTrack) (*GenreRecord, string, string) {
				genres, source, sourceID, err := lookupFallbackArtistGenre(ctx, hc, cfg, tr)
				if err != nil {
					if !cfg.Quiet && !genreErrorIsTransient(err) {
						fmt.Fprintf(os.Stderr, "genres: %s: %v\n", tr.Artist, err)
					}
					return nil, "", ""
				}
				return &GenreRecord{
					Name:      tr.Artist,
					Genres:    genres,
					Source:    source,
					SourceID:  sourceID,
					Missing:   len(genres) == 0,
					CheckedAt: time.Now(),
				}, "artist", tr.ArtistID
			}, func(id string, rec *GenreRecord) {
				result.Entries.Artists[id] = rec
			})
		}

		// Apply artist fallback or queue album lookups for the rest.
		var albumNeeds []genreTrack
		for _, tr := range unresolved {
			if g, source, sourceID := result.Entries.GenresFor("", tr.AlbumID, tr.ArtistIDs...); len(g) > 0 {
				result.Entries.Tracks[tr.TrackID] = &GenreRecord{
					Name:      tr.Name,
					Genres:    g,
					Source:    source,
					SourceID:  sourceID,
					CheckedAt: now,
				}
				result.Fallback++
				continue
			}
			albumNeeds = append(albumNeeds, tr)
		}

		albumTasks := map[string]genreTrack{}
		for _, tr := range albumNeeds {
			if strings.TrimSpace(tr.Release) == "" {
				continue
			}
			rec := result.Entries.Albums[tr.AlbumID]
			if genreRecordFresh(rec, cfg.Refresh, cfg.RetryAfter) {
				continue
			}
			if _, ok := albumTasks[tr.AlbumID]; !ok {
				albumTasks[tr.AlbumID] = tr
			}
		}
		if len(albumTasks) > 0 {
			runGenreLookups(ctx, cfg, albumTasks, func(tr genreTrack) (*GenreRecord, string, string) {
				genres, source, sourceID, err := lookupFallbackAlbumGenre(ctx, hc, cfg, tr)
				if err != nil {
					if !cfg.Quiet && !genreErrorIsTransient(err) {
						fmt.Fprintf(os.Stderr, "genres: %s — %s: %v\n", tr.Artist, tr.Release, err)
					}
					return nil, "", ""
				}
				return &GenreRecord{
					Name:      tr.Release,
					Genres:    genres,
					Source:    source,
					SourceID:  sourceID,
					Missing:   len(genres) == 0,
					CheckedAt: time.Now(),
				}, "album", tr.AlbumID
			}, func(id string, rec *GenreRecord) {
				result.Entries.Albums[id] = rec
			})
		}
	}

	// Finalize each track that was actually attempted, record misses, and
	// count unresolved ones.
	marked := map[string]struct{}{}
	for _, tr := range needs {
		if _, ok := marked[tr.TrackID]; ok {
			continue
		}
		marked[tr.TrackID] = struct{}{}
		if rec := result.Entries.Tracks[tr.TrackID]; rec != nil && len(rec.Genres) > 0 {
			continue
		}
		if g, source, sourceID := result.Entries.GenresFor("", tr.AlbumID, tr.ArtistIDs...); len(g) > 0 {
			result.Entries.Tracks[tr.TrackID] = &GenreRecord{
				Name:      tr.Name,
				Genres:    g,
				Source:    source,
				SourceID:  sourceID,
				CheckedAt: now,
			}
			if strings.HasPrefix(strings.ToLower(source), "jellyfin") {
				result.Jellyfin++
			} else {
				result.Fallback++
			}
			continue
		}
		result.Entries.Tracks[tr.TrackID] = &GenreRecord{
			Name:      tr.Name,
			Missing:   true,
			CheckedAt: now,
		}
		result.Missing++
	}
	for _, tr := range tracks {
		if rec := result.Entries.Tracks[tr.TrackID]; rec != nil && rec.Missing {
			continue
		}
		if g, _, _ := result.Entries.GenresFor(tr.TrackID, tr.AlbumID, tr.ArtistIDs...); len(g) == 0 {
			result.Unresolved++
		}
	}
	return result, nil
}

func runGenreLookups(ctx context.Context, cfg genreConfig, tasks map[string]genreTrack, fn func(genreTrack) (*GenreRecord, string, string), store func(string, *GenreRecord)) {
	list := make([]genreTrack, 0, len(tasks))
	for _, tr := range tasks {
		list = append(list, tr)
	}
	sort.SliceStable(list, func(i, j int) bool { return list[i].Plays > list[j].Plays })
	workers := genreFallbackWorkers
	if len(list) < workers {
		workers = len(list)
	}
	if workers < 1 {
		return
	}
	jobs := make(chan genreTrack)
	var wg sync.WaitGroup
	var mu sync.Mutex
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for tr := range jobs {
				if ctx.Err() != nil {
					continue
				}
				rec, _, id := fn(tr)
				if rec == nil {
					continue
				}
				mu.Lock()
				store(id, rec)
				mu.Unlock()
			}
		}()
	}
	for _, tr := range list {
		select {
		case jobs <- tr:
		case <-ctx.Done():
		}
	}
	close(jobs)
	wg.Wait()
}

// -----------------------------------------------------------------------------
// Jellyfin genre library snapshot and matching
// -----------------------------------------------------------------------------

type jellyfinGenreItem struct {
	ID          string
	Name        string
	Album       string
	AlbumArtist string
	Artists     []string
	Genres      []string
}

type jellyfinGenreLibrary struct {
	audioByTitle map[string][]jellyfinGenreItem
	albumByTitle map[string][]jellyfinGenreItem
	artistByName map[string][]jellyfinGenreItem
}

type jellyfinGenreResponse struct {
	Items []struct {
		ID          string   `json:"Id"`
		Name        string   `json:"Name"`
		Album       string   `json:"Album"`
		AlbumArtist string   `json:"AlbumArtist"`
		Artists     []string `json:"Artists"`
		Genres      []string `json:"Genres"`
	} `json:"Items"`
	TotalRecordCount int `json:"TotalRecordCount"`
}

func fetchJellyfinGenreLibrary(ctx context.Context, hc *httpClient, cfg genreConfig) (*jellyfinGenreLibrary, error) {
	base := strings.TrimRight(strings.TrimSpace(cfg.JellyfinURL), "/")
	if base == "" {
		return nil, nil
	}
	if !strings.Contains(base, "://") {
		base = "https://" + base
	}
	headers := map[string]string{"X-Emby-Token": cfg.JellyfinKey}
	fetch := func(itemType string) ([]jellyfinGenreItem, error) {
		return fetchJellyfinGenreItems(ctx, hc, base, headers, itemType)
	}
	audio, err := fetch("Audio")
	if err != nil {
		return nil, err
	}
	albums, _ := fetch("MusicAlbum")
	artists, _ := fetch("MusicArtist")

	lib := &jellyfinGenreLibrary{
		audioByTitle: map[string][]jellyfinGenreItem{},
		albumByTitle: map[string][]jellyfinGenreItem{},
		artistByName: map[string][]jellyfinGenreItem{},
	}
	add := func(index map[string][]jellyfinGenreItem, key string, item jellyfinGenreItem) {
		key = normalizeArtName(key)
		if key == "" || len(item.Genres) == 0 {
			return
		}
		index[key] = append(index[key], item)
	}
	for _, item := range audio {
		item.Genres = cleanGenreList(item.Genres)
		add(lib.audioByTitle, item.Name, item)
	}
	for _, item := range albums {
		item.Genres = cleanGenreList(item.Genres)
		add(lib.albumByTitle, item.Name, item)
	}
	for _, item := range artists {
		item.Genres = cleanGenreList(item.Genres)
		add(lib.artistByName, item.Name, item)
	}
	return lib, nil
}

func fetchJellyfinGenreItems(ctx context.Context, hc *httpClient, base string, headers map[string]string, itemType string) ([]jellyfinGenreItem, error) {
	getPage := func(start int) ([]jellyfinGenreItem, int, int, error) {
		q := url.Values{}
		q.Set("IncludeItemTypes", itemType)
		q.Set("Recursive", "true")
		q.Set("StartIndex", fmt.Sprintf("%d", start))
		q.Set("Limit", fmt.Sprintf("%d", genreJellyfinPageSize))
		q.Set("Fields", "Genres,Album,Artists,AlbumArtist")
		var resp jellyfinGenreResponse
		if err := hc.getJSONHeaders(ctx, base+"/Items?"+q.Encode(), headers, &resp); err != nil {
			return nil, 0, 0, err
		}
		out := make([]jellyfinGenreItem, 0, len(resp.Items))
		for _, it := range resp.Items {
			genres := cleanGenreList(it.Genres)
			if len(genres) == 0 {
				continue
			}
			out = append(out, jellyfinGenreItem{
				ID:          it.ID,
				Name:        it.Name,
				Album:       it.Album,
				AlbumArtist: it.AlbumArtist,
				Artists:     it.Artists,
				Genres:      genres,
			})
		}
		return out, len(resp.Items), resp.TotalRecordCount, nil
	}

	first, rawFirst, total, err := getPage(0)
	if err != nil {
		return nil, err
	}
	items := append([]jellyfinGenreItem(nil), first...)
	// Advance by the number of raw items the server actually returned rather
	// than the number that had genres, so filtered items never shift later
	// pages. This also adapts when the server caps Limit below our request.
	if rawFirst <= 0 || total <= rawFirst {
		return items, nil
	}
	step := rawFirst
	var starts []int
	for start := step; start < total; start += step {
		starts = append(starts, start)
	}
	type pageResult struct {
		items []jellyfinGenreItem
		err   error
	}
	results := make([]pageResult, len(starts))
	workers := 6
	if len(starts) < workers {
		workers = len(starts)
	}
	jobs := make(chan int)
	var wg sync.WaitGroup
	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := range jobs {
				page, _, _, err := getPage(starts[i])
				results[i] = pageResult{items: page, err: err}
			}
		}()
	}
	for i := range starts {
		select {
		case jobs <- i:
		case <-ctx.Done():
			close(jobs)
			wg.Wait()
			return nil, ctx.Err()
		}
	}
	close(jobs)
	wg.Wait()
	for _, res := range results {
		if res.err != nil {
			return nil, res.err
		}
		items = append(items, res.items...)
	}
	seen := make(map[string]struct{}, len(items))
	unique := items[:0]
	for _, item := range items {
		if item.ID != "" {
			if _, ok := seen[item.ID]; ok {
				continue
			}
			seen[item.ID] = struct{}{}
		}
		unique = append(unique, item)
	}
	return unique, nil
}

func (lib *jellyfinGenreLibrary) match(tr genreTrack, now time.Time) (*GenreRecord, *GenreRecord, string) {
	// Audio match, using the same weighted name/artist/album scoring as the
	// existing Jellyfin artwork and lyric lookups.
	bestScore := 0.0
	var best *jellyfinGenreItem
	for i := range lib.audioByTitle[normalizeArtName(tr.Name)] {
		it := &lib.audioByTitle[normalizeArtName(tr.Name)][i]
		if len(it.Genres) == 0 {
			continue
		}
		artist := jellyfinArtist(it.AlbumArtist, it.Artists)
		score := 0.72*artNameScore(tr.Name, it.Name) +
			0.23*artNameScore(tr.Artist, artist) +
			0.05*artNameScore(tr.Release, it.Album)
		if score < 0.62 || score <= bestScore {
			continue
		}
		bestScore = score
		best = it
	}
	if best != nil {
		return &GenreRecord{
			Name:      tr.Name,
			Genres:    append([]string(nil), best.Genres...),
			Source:    "Jellyfin",
			SourceID:  best.ID,
			CheckedAt: now,
		}, nil, ""
	}

	// Album-level Jellyfin match.
	if strings.TrimSpace(tr.Release) != "" {
		bestScore = 0
		best = nil
		for i := range lib.albumByTitle[normalizeArtName(tr.Release)] {
			it := &lib.albumByTitle[normalizeArtName(tr.Release)][i]
			artist := jellyfinArtist(it.AlbumArtist, it.Artists)
			score := 0.75*artNameScore(tr.Release, it.Name) + 0.25*artNameScore(tr.Artist, artist)
			if score < 0.6 || score <= bestScore {
				continue
			}
			bestScore = score
			best = it
		}
		if best != nil {
			album := &GenreRecord{
				Name:      tr.Release,
				Genres:    append([]string(nil), best.Genres...),
				Source:    "Jellyfin",
				SourceID:  best.ID,
				CheckedAt: now,
			}
			track := &GenreRecord{
				Name:      tr.Name,
				Genres:    append([]string(nil), best.Genres...),
				Source:    "Jellyfin",
				SourceID:  best.ID,
				CheckedAt: now,
			}
			return track, album, "album"
		}
	}

	// Artist-level Jellyfin match.
	bestScore = 0
	best = nil
	for i := range lib.artistByName[normalizeArtName(tr.Artist)] {
		it := &lib.artistByName[normalizeArtName(tr.Artist)][i]
		score := artNameScore(tr.Artist, it.Name)
		if score < 0.82 || score <= bestScore {
			continue
		}
		bestScore = score
		best = it
	}
	if best != nil {
		artist := &GenreRecord{
			Name:      tr.Artist,
			Genres:    append([]string(nil), best.Genres...),
			Source:    "Jellyfin",
			SourceID:  best.ID,
			CheckedAt: now,
		}
		track := &GenreRecord{
			Name:      tr.Name,
			Genres:    append([]string(nil), best.Genres...),
			Source:    "Jellyfin",
			SourceID:  best.ID,
			CheckedAt: now,
		}
		return track, artist, "artist"
	}
	return nil, nil, ""
}

// -----------------------------------------------------------------------------
// Fallback metadata providers
// -----------------------------------------------------------------------------

var errGenreProviderCooling = errors.New("genre provider cooling down")

type genreProviderError struct {
	err        error
	retryAfter time.Duration
}

func (e *genreProviderError) Error() string { return e.err.Error() }
func (e *genreProviderError) Unwrap() error { return e.err }

// getJSONOnce performs one genre metadata request. Unlike the shared fetch
// helper it does not sleep and retry rate-limited responses; fallback lookups
// walk thousands of entities, so a provider-level cooldown is much cheaper
// than blocking a worker on each 429.
func (hc *httpClient) getJSONOnce(ctx context.Context, rawURL string, out any) error {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, rawURL, nil)
	if err != nil {
		return err
	}
	req.Header.Set("Accept", "application/json")
	req.Header.Set("User-Agent", appName+"/"+appVersion)
	resp, err := hc.client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxResponseBytes))
	if err != nil {
		return err
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		apiErr := parseAPIError(resp.StatusCode, body)
		if resp.StatusCode == http.StatusTooManyRequests {
			return &genreProviderError{err: apiErr, retryAfter: parseRetryAfter(resp.Header.Get("Retry-After"))}
		}
		return apiErr
	}
	if err := json.Unmarshal(body, out); err != nil {
		return fmt.Errorf("decode %s: %w (response: %s)", rawURL, err, bodySnippet(body))
	}
	return nil
}

func genreFetchJSON(ctx context.Context, hc *httpClient, cfg genreConfig, provider, rawURL string, out any) error {
	if cfg.gate != nil {
		if wait := cfg.gate.blocked(provider); wait > 0 {
			return fmt.Errorf("%s: %w (%s remaining)", provider, errGenreProviderCooling, wait.Round(time.Second))
		}
	}
	err := hc.getJSONOnce(ctx, rawURL, out)
	if err == nil {
		return nil
	}
	var pe *genreProviderError
	if cfg.gate != nil && errors.As(err, &pe) {
		delay := pe.retryAfter
		if delay <= 0 {
			delay = 30 * time.Second
		}
		if delay > 30*time.Second {
			delay = 30 * time.Second
		}
		cfg.gate.cooldown(provider, delay)
	}
	return err
}

func genreErrorIsTransient(err error) bool {
	if errors.Is(err, errGenreProviderCooling) {
		return true
	}
	var ae *apiError
	return errors.As(err, &ae) && ae.Status == http.StatusTooManyRequests
}

func lookupFallbackArtistGenre(ctx context.Context, hc *httpClient, cfg genreConfig, tr genreTrack) ([]string, string, string, error) {
	genres, id, audioErr := lookupTheAudioDBArtistGenre(ctx, hc, cfg, tr.Artist)
	if len(genres) > 0 {
		return genres, "TheAudioDB", id, nil
	}
	itunesGenres, itunesID, itunesErr := lookupITunesArtistGenre(ctx, hc, cfg, tr.Artist)
	if len(itunesGenres) > 0 {
		return itunesGenres, "iTunes", itunesID, nil
	}
	// A provider that answered with no genre is still a usable answer; cache it
	// as missing instead of retrying the entity on every run.
	if audioErr == nil || itunesErr == nil {
		return nil, "", "", nil
	}
	if audioErr != nil {
		return nil, "", "", audioErr
	}
	return nil, "", "", itunesErr
}

func lookupFallbackAlbumGenre(ctx context.Context, hc *httpClient, cfg genreConfig, tr genreTrack) ([]string, string, string, error) {
	genres, id, audioErr := lookupTheAudioDBAlbumGenre(ctx, hc, cfg, tr.Artist, tr.Release)
	if len(genres) > 0 {
		return genres, "TheAudioDB", id, nil
	}
	itunesGenres, itunesID, itunesErr := lookupITunesAlbumGenre(ctx, hc, cfg, tr.Artist, tr.Release)
	if len(itunesGenres) > 0 {
		return itunesGenres, "iTunes", itunesID, nil
	}
	if audioErr == nil || itunesErr == nil {
		return nil, "", "", nil
	}
	if audioErr != nil {
		return nil, "", "", audioErr
	}
	return nil, "", "", itunesErr
}

func audioDBKey(key string) string {
	key = strings.TrimSpace(key)
	if key == "" {
		return "123"
	}
	return key
}

func lookupTheAudioDBArtistGenre(ctx context.Context, hc *httpClient, cfg genreConfig, artist string) ([]string, string, error) {
	u := "https://www.theaudiodb.com/api/v1/json/" + url.PathEscape(audioDBKey(cfg.AudioDBKey)) + "/search.php?s=" + url.QueryEscape(artist)
	var resp struct {
		Artists []struct {
			ID        string `json:"idArtist"`
			StrArtist string `json:"strArtist"`
			StrGenre  string `json:"strGenre"`
			StrStyle  string `json:"strStyle"`
		} `json:"artists"`
	}
	if err := genreFetchJSON(ctx, hc, cfg, "TheAudioDB", u, &resp); err != nil {
		return nil, "", err
	}
	best := 0.0
	var bestID string
	var genres []string
	for _, item := range resp.Artists {
		score := artNameScore(artist, item.StrArtist)
		if score < 0.8 || score <= best {
			continue
		}
		g := cleanGenreList([]string{item.StrGenre})
		if len(g) == 0 {
			g = cleanGenreList([]string{item.StrStyle})
		}
		if len(g) == 0 {
			continue
		}
		best = score
		bestID = item.ID
		genres = g
	}
	return genres, bestID, nil
}

func lookupTheAudioDBAlbumGenre(ctx context.Context, hc *httpClient, cfg genreConfig, artist, album string) ([]string, string, error) {
	q := url.Values{}
	q.Set("a", album)
	q.Set("s", artist)
	u := "https://www.theaudiodb.com/api/v1/json/" + url.PathEscape(audioDBKey(cfg.AudioDBKey)) + "/searchalbum.php?" + q.Encode()
	var resp struct {
		Albums []struct {
			ID        string `json:"idAlbum"`
			StrAlbum  string `json:"strAlbum"`
			StrArtist string `json:"strArtist"`
			StrGenre  string `json:"strGenre"`
		} `json:"album"`
	}
	if err := genreFetchJSON(ctx, hc, cfg, "TheAudioDB", u, &resp); err != nil {
		return nil, "", err
	}
	best := 0.0
	var bestID string
	var genres []string
	for _, item := range resp.Albums {
		score := 0.75*artNameScore(album, item.StrAlbum) + 0.25*artNameScore(artist, item.StrArtist)
		if score < 0.6 || score <= best {
			continue
		}
		g := cleanGenreList([]string{item.StrGenre})
		if len(g) == 0 {
			continue
		}
		best = score
		bestID = item.ID
		genres = g
	}
	return genres, bestID, nil
}

func lookupITunesArtistGenre(ctx context.Context, hc *httpClient, cfg genreConfig, artist string) ([]string, string, error) {
	q := url.Values{}
	q.Set("term", artist)
	q.Set("entity", "musicArtist")
	q.Set("limit", "5")
	var resp struct {
		Results []struct {
			ArtistID         int64  `json:"artistId"`
			ArtistName       string `json:"artistName"`
			PrimaryGenreName string `json:"primaryGenreName"`
		} `json:"results"`
	}
	if err := genreFetchJSON(ctx, hc, cfg, "iTunes", "https://itunes.apple.com/search?"+q.Encode(), &resp); err != nil {
		return nil, "", err
	}
	best := 0.0
	var bestID string
	var genres []string
	for _, item := range resp.Results {
		score := artNameScore(artist, item.ArtistName)
		g := cleanGenreList([]string{item.PrimaryGenreName})
		if score < 0.8 || score <= best || len(g) == 0 {
			continue
		}
		best = score
		bestID = fmt.Sprintf("%d", item.ArtistID)
		genres = g
	}
	return genres, bestID, nil
}

func lookupITunesAlbumGenre(ctx context.Context, hc *httpClient, cfg genreConfig, artist, album string) ([]string, string, error) {
	q := url.Values{}
	q.Set("term", strings.TrimSpace(artist+" "+album))
	q.Set("entity", "album")
	q.Set("limit", "5")
	var resp struct {
		Results []struct {
			CollectionID     int64  `json:"collectionId"`
			CollectionName   string `json:"collectionName"`
			ArtistName       string `json:"artistName"`
			PrimaryGenreName string `json:"primaryGenreName"`
		} `json:"results"`
	}
	if err := genreFetchJSON(ctx, hc, cfg, "iTunes", "https://itunes.apple.com/search?"+q.Encode(), &resp); err != nil {
		return nil, "", err
	}
	best := 0.0
	var bestID string
	var genres []string
	for _, item := range resp.Results {
		// Strip common edition suffixes before comparing album names.
		candidate := item.CollectionName
		if i := strings.Index(strings.ToLower(candidate), " - single"); i > 0 {
			candidate = candidate[:i]
		}
		score := 0.75*artNameScore(album, candidate) + 0.25*artNameScore(artist, item.ArtistName)
		g := cleanGenreList([]string{item.PrimaryGenreName})
		if score < 0.6 || score <= best || len(g) == 0 {
			continue
		}
		best = score
		bestID = fmt.Sprintf("%d", item.CollectionID)
		genres = g
	}
	return genres, bestID, nil
}
