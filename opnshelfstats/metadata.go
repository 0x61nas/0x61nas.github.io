package main

import (
	"context"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// -----------------------------------------------------------------------------
// TMDB metadata and poster cache
// -----------------------------------------------------------------------------

const (
	tmdbImageBase = "https://image.tmdb.org/t/p/w500"
	metaRetryAge  = 7 * 24 * time.Hour
)

type personMeta struct {
	ID          string `json:"id"`
	Name        string `json:"name"`
	ProfilePath string `json:"profile_path,omitempty"`
}

type movieMeta struct {
	ID               string       `json:"id"`
	Title            string       `json:"title"`
	OriginalTitle    string       `json:"original_title,omitempty"`
	ReleaseDate      string       `json:"release_date,omitempty"`
	Runtime          float64      `json:"runtime,omitempty"`
	Genres           []string     `json:"genres,omitempty"`
	People           []personMeta `json:"people,omitempty"`
	PosterPath       string       `json:"poster_path,omitempty"`
	BackdropPath     string       `json:"backdrop_path,omitempty"`
	VoteAverage      float64      `json:"vote_average,omitempty"`
	Overview         string       `json:"overview,omitempty"`
	MetaCheckedAt    time.Time    `json:"meta_checked_at,omitempty"`
	CreditsCheckedAt time.Time    `json:"credits_checked_at,omitempty"`
	MetaMissing      bool         `json:"meta_missing,omitempty"`
	PosterFile       string       `json:"poster_file,omitempty"`
	PosterSourceURL  string       `json:"poster_source_url,omitempty"`
	PosterCheckedAt  time.Time    `json:"poster_checked_at,omitempty"`
	PosterMissing    bool         `json:"poster_missing,omitempty"`
}

type showMeta struct {
	ID               string       `json:"id"`
	Name             string       `json:"name"`
	OriginalName     string       `json:"original_name,omitempty"`
	FirstAirDate     string       `json:"first_air_date,omitempty"`
	EpisodeRuntime   float64      `json:"episode_runtime,omitempty"`
	Genres           []string     `json:"genres,omitempty"`
	People           []personMeta `json:"people,omitempty"`
	PosterPath       string       `json:"poster_path,omitempty"`
	BackdropPath     string       `json:"backdrop_path,omitempty"`
	VoteAverage      float64      `json:"vote_average,omitempty"`
	Overview         string       `json:"overview,omitempty"`
	NumberOfSeasons  int          `json:"number_of_seasons,omitempty"`
	NumberOfEpisodes int          `json:"number_of_episodes,omitempty"`
	MetaCheckedAt    time.Time    `json:"meta_checked_at,omitempty"`
	CreditsCheckedAt time.Time    `json:"credits_checked_at,omitempty"`
	MetaMissing      bool         `json:"meta_missing,omitempty"`
	PosterFile       string       `json:"poster_file,omitempty"`
	PosterSourceURL  string       `json:"poster_source_url,omitempty"`
	PosterCheckedAt  time.Time    `json:"poster_checked_at,omitempty"`
	PosterMissing    bool         `json:"poster_missing,omitempty"`
}

type episodeMeta struct {
	Key           string    `json:"key"`
	ShowID        string    `json:"show_id"`
	Season        int       `json:"season"`
	Episode       int       `json:"episode"`
	Name          string    `json:"name,omitempty"`
	Overview      string    `json:"overview,omitempty"`
	AirDate       string    `json:"air_date,omitempty"`
	Runtime       float64   `json:"runtime,omitempty"`
	StillPath     string    `json:"still_path,omitempty"`
	VoteAverage   float64   `json:"vote_average,omitempty"`
	MetaCheckedAt time.Time `json:"meta_checked_at,omitempty"`
	MetaMissing   bool      `json:"meta_missing,omitempty"`
}

type enrichOptions struct {
	API      string
	Artwork  bool
	Refresh  bool
	ArtRetry bool
	Quiet    bool
	OutDir   string
	ArtDir   string
	Prefix   string
}

type tmdbCredit struct {
	ID          int    `json:"id"`
	Name        string `json:"name"`
	ProfilePath string `json:"profile_path"`
	Job         string `json:"job"`
}

type tmdbCredits struct {
	Cast []tmdbCredit `json:"cast"`
	Crew []tmdbCredit `json:"crew"`
}

type tmdbMovie struct {
	ID            int     `json:"id"`
	Title         string  `json:"title"`
	OriginalTitle string  `json:"original_title"`
	ReleaseDate   string  `json:"release_date"`
	Runtime       float64 `json:"runtime"`
	Genres        []struct {
		Name string `json:"name"`
	} `json:"genres"`
	PosterPath   string      `json:"poster_path"`
	BackdropPath string      `json:"backdrop_path"`
	VoteAverage  float64     `json:"vote_average"`
	Overview     string      `json:"overview"`
	Credits      tmdbCredits `json:"credits"`
}

type tmdbShow struct {
	ID             int    `json:"id"`
	Name           string `json:"name"`
	OriginalName   string `json:"original_name"`
	FirstAirDate   string `json:"first_air_date"`
	EpisodeRunTime []int  `json:"episode_run_time"`
	Genres         []struct {
		Name string `json:"name"`
	} `json:"genres"`
	PosterPath       string      `json:"poster_path"`
	BackdropPath     string      `json:"backdrop_path"`
	VoteAverage      float64     `json:"vote_average"`
	Overview         string      `json:"overview"`
	NumberOfSeasons  int         `json:"number_of_seasons"`
	NumberOfEpisodes int         `json:"number_of_episodes"`
	Credits          tmdbCredits `json:"credits"`
}

type tmdbSeason struct {
	Name         string `json:"name"`
	SeasonNumber int    `json:"season_number"`
	Episodes     []struct {
		AirDate       string  `json:"air_date"`
		EpisodeNumber int     `json:"episode_number"`
		Name          string  `json:"name"`
		Overview      string  `json:"overview"`
		Runtime       float64 `json:"runtime"`
		SeasonNumber  int     `json:"season_number"`
		StillPath     string  `json:"still_path"`
		VoteAverage   float64 `json:"vote_average"`
	} `json:"episodes"`
}

func enrichCache(ctx context.Context, hc *httpClient, cache *dataCache, opts enrichOptions) error {
	if opts.API == "" {
		return nil
	}
	if opts.Artwork {
		if err := os.MkdirAll(opts.ArtDir, 0o755); err != nil {
			opts.Artwork = false
		}
	}
	opts.Prefix = artworkPrefix(opts.OutDir, opts.ArtDir)
	cache.Meta.ArtPrefix = opts.Prefix
	if cache.SeasonCheck == nil {
		cache.SeasonCheck = map[string]time.Time{}
	}

	movieIDs := map[string]struct{}{}
	showIDs := map[string]struct{}{}
	seasonKeys := map[string]struct{}{}

	for _, w := range cache.Movies {
		movieIDs[w.MovieID] = struct{}{}
	}
	for _, e := range cache.Episodes {
		showIDs[e.ShowID] = struct{}{}
		seasonKeys[seasonKey(e.ShowID, e.Season)] = struct{}{}
	}
	for _, r := range cache.Ratings {
		switch r.Kind {
		case "movie":
			movieIDs[r.MediaID] = struct{}{}
		case "show":
			showIDs[r.MediaID] = struct{}{}
		case "season":
			showIDs[r.MediaID] = struct{}{}
			if r.Season > 0 {
				seasonKeys[seasonKey(r.MediaID, r.Season)] = struct{}{}
			}
		case "episode":
			showIDs[r.MediaID] = struct{}{}
			if r.Season > 0 && r.Episode > 0 {
				seasonKeys[seasonKey(r.MediaID, r.Season)] = struct{}{}
			}
		}
	}
	for _, item := range cache.ListItems {
		switch item.Kind {
		case "movie":
			movieIDs[item.MediaID] = struct{}{}
		case "show":
			showIDs[item.MediaID] = struct{}{}
		case "season":
			showIDs[item.MediaID] = struct{}{}
		case "episode":
			showIDs[item.MediaID] = struct{}{}
		}
	}

	ids := sortedKeys(movieIDs)
	total := len(ids) + len(sortedKeys(showIDs)) + len(seasonKeys)
	done := 0
	failures := 0
	progress := func(label string) {
		done++
		if !opts.Quiet && (done == 1 || done%25 == 0 || done == total) {
			fmt.Fprintf(os.Stderr, "metadata %d/%d: %s\n", done, total, label)
		}
	}

	for _, id := range ids {
		meta := cache.MovieMeta[id]
		if meta == nil {
			meta = &movieMeta{ID: id}
			cache.MovieMeta[id] = meta
		}
		if shouldFetch(meta.MetaCheckedAt, meta.MetaMissing, opts.Refresh) || (meta.CreditsCheckedAt.IsZero() && !meta.MetaMissing) {
			if fetched, err := fetchMovieMeta(ctx, hc, opts.API, id); err != nil {
				meta.MetaMissing = true
				failures++
			} else {
				fetched.PosterFile = meta.PosterFile
				fetched.PosterSourceURL = meta.PosterSourceURL
				fetched.PosterCheckedAt = meta.PosterCheckedAt
				fetched.PosterMissing = meta.PosterMissing
				*cache.MovieMeta[id] = *fetched
				meta = cache.MovieMeta[id]
			}
			meta.MetaCheckedAt = time.Now()
		}
		if opts.Artwork && shouldFetch(meta.PosterCheckedAt, meta.PosterMissing, opts.ArtRetry || opts.Refresh) && strings.TrimSpace(meta.PosterPath) != "" {
			file, src, err := downloadArtwork(ctx, hc, opts, "movie-"+id, tmdbImageBase+meta.PosterPath)
			if err != nil {
				meta.PosterMissing = true
			} else {
				meta.PosterFile, meta.PosterSourceURL, meta.PosterMissing = file, src, false
			}
			meta.PosterCheckedAt = time.Now()
		}
		progress("movie " + id)
	}

	for _, id := range sortedKeys(showIDs) {
		meta := cache.ShowMeta[id]
		if meta == nil {
			meta = &showMeta{ID: id}
			cache.ShowMeta[id] = meta
		}
		if shouldFetch(meta.MetaCheckedAt, meta.MetaMissing, opts.Refresh) || (meta.CreditsCheckedAt.IsZero() && !meta.MetaMissing) {
			if fetched, err := fetchShowMeta(ctx, hc, opts.API, id); err != nil {
				meta.MetaMissing = true
				failures++
			} else {
				fetched.PosterFile = meta.PosterFile
				fetched.PosterSourceURL = meta.PosterSourceURL
				fetched.PosterCheckedAt = meta.PosterCheckedAt
				fetched.PosterMissing = meta.PosterMissing
				*cache.ShowMeta[id] = *fetched
				meta = cache.ShowMeta[id]
			}
			meta.MetaCheckedAt = time.Now()
		}
		if opts.Artwork && shouldFetch(meta.PosterCheckedAt, meta.PosterMissing, opts.ArtRetry || opts.Refresh) && strings.TrimSpace(meta.PosterPath) != "" {
			file, src, err := downloadArtwork(ctx, hc, opts, "show-"+id, tmdbImageBase+meta.PosterPath)
			if err != nil {
				meta.PosterMissing = true
			} else {
				meta.PosterFile, meta.PosterSourceURL, meta.PosterMissing = file, src, false
			}
			meta.PosterCheckedAt = time.Now()
		}
		progress("show " + id)
	}

	for _, key := range sortedKeys(seasonKeys) {
		showID, season, ok := splitSeasonKey(key)
		if !ok {
			continue
		}
		if !opts.Refresh && !cache.SeasonCheck[key].IsZero() {
			continue
		}
		if err := fetchSeason(ctx, hc, opts.API, cache, showID, season, opts.Refresh); err != nil {
			failures++
		} else {
			cache.SeasonCheck[key] = time.Now()
		}
		progress(fmt.Sprintf("show %s season %d", showID, season))
	}

	if err := enrichProfile(ctx, hc, cache, opts); err != nil {
		failures++
	}
	for i := range cache.Follows {
		if strings.TrimSpace(cache.Follows[i].Handle) == "" {
			cache.Follows[i].Handle = handleForDID(ctx, hc, cache.Follows[i].SubjectDID)
		}
	}

	sort.SliceStable(cache.Follows, func(i, j int) bool {
		return cache.Follows[i].Created.Before(cache.Follows[j].Created)
	})

	if failures > 0 {
		return fmt.Errorf("%d metadata lookups failed", failures)
	}
	return nil
}

func shouldFetch(checkedAt time.Time, missing bool, refresh bool) bool {
	if refresh {
		return true
	}
	if checkedAt.IsZero() {
		return true
	}
	if !missing {
		return false
	}
	return time.Since(checkedAt) > metaRetryAge
}

func fetchMovieMeta(ctx context.Context, hc *httpClient, api, id string) (*movieMeta, error) {
	var out tmdbMovie
	if err := hc.getJSON(ctx, api+"/movies/tmdb/"+urlPath(id), &out); err != nil {
		return nil, err
	}
	meta := &movieMeta{
		ID:               id,
		Title:            cleanSpace(out.Title),
		OriginalTitle:    cleanSpace(out.OriginalTitle),
		ReleaseDate:      cleanSpace(out.ReleaseDate),
		Runtime:          out.Runtime,
		People:           peopleFromCredits(out.Credits),
		PosterPath:       cleanSpace(out.PosterPath),
		BackdropPath:     cleanSpace(out.BackdropPath),
		VoteAverage:      out.VoteAverage,
		Overview:         cleanSpace(out.Overview),
		CreditsCheckedAt: time.Now(),
	}
	for _, g := range out.Genres {
		if name := cleanSpace(g.Name); name != "" {
			meta.Genres = append(meta.Genres, name)
		}
	}
	if meta.Title == "" {
		meta.Title = "Movie " + id
	}
	return meta, nil
}

func fetchShowMeta(ctx context.Context, hc *httpClient, api, id string) (*showMeta, error) {
	var out tmdbShow
	if err := hc.getJSON(ctx, api+"/shows/tmdb/"+urlPath(id), &out); err != nil {
		return nil, err
	}
	meta := &showMeta{
		ID:               id,
		Name:             cleanSpace(out.Name),
		OriginalName:     cleanSpace(out.OriginalName),
		FirstAirDate:     cleanSpace(out.FirstAirDate),
		Genres:           nil,
		People:           peopleFromCredits(out.Credits),
		PosterPath:       cleanSpace(out.PosterPath),
		BackdropPath:     cleanSpace(out.BackdropPath),
		VoteAverage:      out.VoteAverage,
		Overview:         cleanSpace(out.Overview),
		NumberOfSeasons:  out.NumberOfSeasons,
		NumberOfEpisodes: out.NumberOfEpisodes,
		CreditsCheckedAt: time.Now(),
	}
	if len(out.EpisodeRunTime) > 0 {
		meta.EpisodeRuntime = float64(out.EpisodeRunTime[0])
	}
	for _, g := range out.Genres {
		if name := cleanSpace(g.Name); name != "" {
			meta.Genres = append(meta.Genres, name)
		}
	}
	if meta.Name == "" {
		meta.Name = "Show " + id
	}
	return meta, nil
}

func peopleFromCredits(credits tmdbCredits) []personMeta {
	seen := map[string]struct{}{}
	people := make([]personMeta, 0, len(credits.Cast)+4)
	add := func(credit tmdbCredit) {
		name := cleanSpace(credit.Name)
		if credit.ID == 0 || name == "" {
			return
		}
		id := strconv.Itoa(credit.ID)
		if _, ok := seen[id]; ok {
			return
		}
		seen[id] = struct{}{}
		people = append(people, personMeta{
			ID:          id,
			Name:        name,
			ProfilePath: cleanSpace(credit.ProfilePath),
		})
	}
	for _, credit := range credits.Cast {
		add(credit)
	}
	for _, credit := range credits.Crew {
		switch strings.ToLower(cleanSpace(credit.Job)) {
		case "director", "creator":
			add(credit)
		}
	}
	return people
}

func attachArtistPhotos(ctx context.Context, hc *httpClient, page *PageData, prefix, artDir string, download bool) {
	for i := range page.TopArtists {
		artist := &page.TopArtists[i]
		profilePath := strings.TrimSpace(artist.ProfilePath)
		if profilePath == "" {
			continue
		}
		key := "person-" + artist.ID
		ext := extensionForURL(profilePath)
		file := cacheKey(key) + ext
		dest := filepath.Join(artDir, file)
		if info, err := os.Stat(dest); err == nil && info.Size() > 0 {
			artist.Photo = artURL(prefix, file)
			continue
		}
		if !download {
			continue
		}
		downloaded, _, err := downloadArtworkNamed(ctx, hc, enrichOptions{Artwork: true, ArtDir: artDir}, key, tmdbImageBase+profilePath, ext)
		if err == nil {
			artist.Photo = artURL(prefix, downloaded)
		}
	}
}

func fetchSeason(ctx context.Context, hc *httpClient, api string, cache *dataCache, showID string, season int, refresh bool) error {
	var out tmdbSeason
	if err := hc.getJSON(ctx, fmt.Sprintf("%s/shows/tmdb/%s/season/%d", api, urlPath(showID), season), &out); err != nil {
		return err
	}
	now := time.Now()
	for _, ep := range out.Episodes {
		if ep.EpisodeNumber <= 0 {
			continue
		}
		key := episodeKey(showID, season, ep.EpisodeNumber)
		meta := cache.EpisodeMeta[key]
		if meta == nil {
			meta = &episodeMeta{Key: key, ShowID: showID, Season: season, Episode: ep.EpisodeNumber}
			cache.EpisodeMeta[key] = meta
		}
		if !refresh && !meta.MetaCheckedAt.IsZero() && !meta.MetaMissing {
			continue
		}
		meta.Name = cleanSpace(ep.Name)
		meta.Overview = cleanSpace(ep.Overview)
		meta.AirDate = cleanSpace(ep.AirDate)
		meta.Runtime = ep.Runtime
		meta.StillPath = cleanSpace(ep.StillPath)
		meta.VoteAverage = ep.VoteAverage
		meta.MetaCheckedAt = now
		meta.MetaMissing = false
	}
	return nil
}

func enrichProfile(ctx context.Context, hc *httpClient, cache *dataCache, opts enrichOptions) error {
	profile := &cache.Profile
	if strings.TrimSpace(profile.AvatarCID) == "" || strings.TrimSpace(cache.Meta.PDS) == "" {
		return nil
	}
	if !shouldFetch(profile.AvatarCheckedAt, profile.AvatarMissing, opts.ArtRetry || opts.Refresh) {
		return nil
	}
	blobURL := strings.TrimRight(cache.Meta.PDS, "/") +
		"/xrpc/com.atproto.sync.getBlob?did=" + urlQuery(cache.Meta.DID) +
		"&cid=" + urlQuery(profile.AvatarCID)
	ext := extensionForMime(profile.AvatarMime)
	file, _, err := downloadArtworkNamed(ctx, hc, opts, "avatar-"+cache.Meta.DID, blobURL, ext)
	profile.AvatarCheckedAt = time.Now()
	if err != nil {
		profile.AvatarMissing = true
		return err
	}
	profile.AvatarFile = file
	profile.AvatarSourceURL = blobURL
	profile.AvatarMissing = false
	return nil
}

func downloadArtwork(ctx context.Context, hc *httpClient, opts enrichOptions, key, rawURL string) (string, string, error) {
	ext := extensionForURL(rawURL)
	return downloadArtworkNamed(ctx, hc, opts, key, rawURL, ext)
}

func downloadArtworkNamed(ctx context.Context, hc *httpClient, opts enrichOptions, key, rawURL, ext string) (string, string, error) {
	if !opts.Artwork {
		return "", rawURL, nil
	}
	file := cacheKey(key) + ext
	dest := filepath.Join(opts.ArtDir, file)
	if info, err := os.Stat(dest); err == nil && info.Size() > 0 {
		return file, rawURL, nil
	}
	body, header, err := hc.getBytes(ctx, rawURL, nil)
	if err != nil {
		return "", rawURL, err
	}
	if len(body) < 512 {
		return "", rawURL, fmt.Errorf("image too small (%d bytes)", len(body))
	}
	if ct := header.Get("Content-Type"); ct != "" && !strings.HasPrefix(ct, "image/") && !strings.HasPrefix(ct, "application/octet-stream") {
		return "", rawURL, fmt.Errorf("unexpected content type %q", ct)
	}
	if err := os.MkdirAll(opts.ArtDir, 0o755); err != nil {
		return "", rawURL, err
	}
	if err := writeFileAtomic(dest, body, 0o644); err != nil {
		return "", rawURL, err
	}
	return file, rawURL, nil
}

func artworkPrefix(outputDir, artDir string) string {
	absOut, err := filepath.Abs(outputDir)
	if err != nil {
		absOut = outputDir
	}
	absArt, err := filepath.Abs(artDir)
	if err != nil {
		absArt = artDir
	}
	rel, err := filepath.Rel(absOut, absArt)
	if err != nil {
		return filepath.ToSlash(strings.TrimRight(artDir, "/")) + "/"
	}
	rel = filepath.ToSlash(rel)
	if rel == "." {
		return ""
	}
	return strings.TrimRight(rel, "/") + "/"
}

func writeFileAtomic(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	tmp, err := os.CreateTemp(dir, ".openshelfstats-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Chmod(perm); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmpName, path)
}

func seasonKey(showID string, season int) string {
	return showID + "/" + strconv.Itoa(season)
}

func splitSeasonKey(key string) (showID string, season int, ok bool) {
	idx := strings.LastIndex(key, "/")
	if idx <= 0 {
		return "", 0, false
	}
	n, err := strconv.Atoi(key[idx+1:])
	if err != nil {
		return "", 0, false
	}
	return key[:idx], n, true
}

func episodeKey(showID string, season, episode int) string {
	return fmt.Sprintf("%s/%d/%d", showID, season, episode)
}

func sortedKeys(m map[string]struct{}) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func extensionForURL(raw string) string {
	path := raw
	if idx := strings.IndexAny(path, "?#"); idx >= 0 {
		path = path[:idx]
	}
	switch strings.ToLower(filepath.Ext(path)) {
	case ".jpg", ".jpeg":
		return ".jpg"
	case ".png":
		return ".png"
	case ".webp":
		return ".webp"
	case ".gif":
		return ".gif"
	default:
		return ".jpg"
	}
}

func urlPath(value string) string {
	return url.PathEscape(strings.TrimSpace(value))
}

func urlQuery(value string) string {
	return url.QueryEscape(strings.TrimSpace(value))
}

func extensionForMime(mime string) string {
	switch strings.ToLower(strings.TrimSpace(mime)) {
	case "image/png":
		return ".png"
	case "image/webp":
		return ".webp"
	case "image/gif":
		return ".gif"
	default:
		return ".jpg"
	}
}
