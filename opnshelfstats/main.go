package main

import (
	"context"
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// -----------------------------------------------------------------------------
// CLI, record fetching, identity resolution, and the on-disk data cache
// -----------------------------------------------------------------------------

//go:embed template.html
var templateFS embed.FS

const (
	appName            = "opnshelfstats"
	appVersion         = "0.1.0"
	defaultRepo        = "did:plc:3bccblko4lpuzhhpootcbhqm"
	defaultAPI         = "https://api.opnshelf.xyz"
	recordsPerPage     = 100
	defaultHTTPTimeout = 30 * time.Second
	maxResponseBytes   = 16 << 20
	dataCacheVersion   = 1
)

const (
	collEpisode  = "xyz.opnshelf.episode"
	collFollow   = "xyz.opnshelf.follow"
	collList     = "xyz.opnshelf.list"
	collListItem = "xyz.opnshelf.list.item"
	collMovie    = "xyz.opnshelf.movie"
	collProfile  = "xyz.opnshelf.profile"
	collRating   = "xyz.opnshelf.rating"
)

var allCollections = []string{
	collEpisode,
	collFollow,
	collList,
	collListItem,
	collMovie,
	collProfile,
	collRating,
}

// cacheMeta is the repo-level metadata saved alongside the records.
type cacheMeta struct {
	Handle      string         `json:"handle,omitempty"`
	DID         string         `json:"did"`
	PDS         string         `json:"pds,omitempty"`
	TZ          string         `json:"tz,omitempty"`
	SyncedAt    time.Time      `json:"synced_at"`
	Skipped     int            `json:"skipped"`
	Estimated   int            `json:"estimated_watched_at"`
	Collections map[string]int `json:"collections,omitempty"`
	ArtPrefix   string         `json:"art_prefix,omitempty"`
}

type profileRecord struct {
	DisplayName     string    `json:"display_name,omitempty"`
	AvatarCID       string    `json:"avatar_cid,omitempty"`
	AvatarMime      string    `json:"avatar_mime,omitempty"`
	AvatarFile      string    `json:"avatar_file,omitempty"`
	AvatarSourceURL string    `json:"avatar_source_url,omitempty"`
	AvatarMissing   bool      `json:"avatar_missing,omitempty"`
	AvatarCheckedAt time.Time `json:"avatar_checked_at,omitempty"`
	CreatedAt       time.Time `json:"created_at,omitempty"`
	UpdatedAt       time.Time `json:"updated_at,omitempty"`
}

type followRecord struct {
	URI        string    `json:"uri"`
	SubjectDID string    `json:"subject_did"`
	Handle     string    `json:"handle,omitempty"`
	Created    time.Time `json:"created"`
}

type listRecord struct {
	URI         string    `json:"uri"`
	RKey        string    `json:"rkey,omitempty"`
	Name        string    `json:"name"`
	Slug        string    `json:"slug"`
	Description string    `json:"description,omitempty"`
	IsDefault   bool      `json:"is_default"`
	Created     time.Time `json:"created"`
}

type listItemRecord struct {
	URI      string    `json:"uri"`
	ListRKey string    `json:"list_rkey"`
	MediaID  string    `json:"media_id"`
	Kind     string    `json:"media_type"`
	Season   int       `json:"season,omitempty"`
	Episode  int       `json:"episode,omitempty"`
	Created  time.Time `json:"created"`
}

type movieWatch struct {
	URI     string    `json:"uri"`
	MovieID string    `json:"movie_id"`
	Source  string    `json:"source,omitempty"`
	Watched time.Time `json:"watched"`
	Created time.Time `json:"created"`
}

type episodeWatch struct {
	URI     string    `json:"uri"`
	ShowID  string    `json:"show_id"`
	Source  string    `json:"source,omitempty"`
	Season  int       `json:"season"`
	Episode int       `json:"episode"`
	Watched time.Time `json:"watched"`
	Created time.Time `json:"created"`
}

type ratingRecord struct {
	URI     string    `json:"uri"`
	Kind    string    `json:"media_type"`
	MediaID string    `json:"media_id"`
	Season  int       `json:"season,omitempty"`
	Episode int       `json:"episode,omitempty"`
	Rating  int       `json:"rating"`
	Created time.Time `json:"created"`
}

// dataCache is both the in-memory model and the JSON file written next to the
// generated page. Watch records stay compact; titles, posters, genres, and
// runtimes live once in the metadata maps.
type dataCache struct {
	Version     int                     `json:"version"`
	Meta        cacheMeta               `json:"meta"`
	Profile     profileRecord           `json:"profile"`
	Follows     []followRecord          `json:"follows"`
	Lists       []listRecord            `json:"lists"`
	Movies      []movieWatch            `json:"movies"`
	Episodes    []episodeWatch          `json:"episodes"`
	Ratings     []ratingRecord          `json:"ratings"`
	ListItems   []listItemRecord        `json:"list_items"`
	MovieMeta   map[string]*movieMeta   `json:"movie_meta"`
	ShowMeta    map[string]*showMeta    `json:"show_meta"`
	EpisodeMeta map[string]*episodeMeta `json:"episode_meta"`
	SeasonCheck map[string]time.Time    `json:"season_checked,omitempty"`
}

func emptyCache() dataCache {
	return dataCache{
		Version:     dataCacheVersion,
		MovieMeta:   map[string]*movieMeta{},
		ShowMeta:    map[string]*showMeta{},
		EpisodeMeta: map[string]*episodeMeta{},
		SeasonCheck: map[string]time.Time{},
	}
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "%s: %v\n", appName, err)
		os.Exit(1)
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

func run() error {
	var (
		atFlag       = flag.String("at", "", "AT-URI, e.g. at://did:plc:.../xyz.opnshelf.movie")
		repoFlag     = flag.String("repo", defaultRepo, "repo DID or handle")
		pdsFlag      = flag.String("pds", "", "PDS base URL (resolved from the DID document when empty)")
		apiFlag      = flag.String("api", defaultAPI, "Opnshelf metadata API base URL")
		outFlag      = flag.String("out", "index.html", "output HTML file")
		tzFlag       = flag.String("tz", "Local", "IANA time zone for display and daily buckets")
		titleFlag    = flag.String("title", "", "page title")
		topFlag      = flag.Int("top", 15, "number of rows in top lists")
		artistsFlag  = flag.Int("artists", 10, "number of most-watched artists to show")
		recentFlag   = flag.Int("recent", 30, "number of recent watches to show")
		fullLogFlag  = flag.Bool("full-log", false, "include every watch in a collapsible table")
		maxFlag      = flag.Int("max-records", 0, "maximum records to fetch per collection (0 = all)")
		timeoutFlag  = flag.Duration("timeout", defaultHTTPTimeout, "per-request HTTP timeout")
		quietFlag    = flag.Bool("quiet", false, "suppress progress output")
		versionFlag  = flag.Bool("version", false, "print version and exit")
		offlineFlag  = flag.Bool("offline", false, "generate from the JSON cache without fetching records")
		cacheFlag    = flag.String("cache", "", "JSON data cache file (default: <output dir>/cache.json)")
		artworkFlag  = flag.Bool("artwork", true, "download and cache posters")
		artworkDir   = flag.String("artwork-dir", "", "artwork cache directory (default: <output dir>/artwork)")
		artworkRetry = flag.Bool("artwork-refresh", false, "re-check posters that were previously marked missing")
		metaRefresh  = flag.Bool("metadata-refresh", false, "re-fetch every TMDB metadata record")
		dynamicTheme = flag.Bool("dynamic-theme", true, "pick a Gruvbox accent from the top poster's dominant hue")
	)

	flag.Parse()

	if *versionFlag {
		fmt.Printf("%s %s\n", appName, appVersion)
		return nil
	}
	if *topFlag < 1 {
		return fmt.Errorf("-top must be at least 1")
	}
	if *artistsFlag < 1 {
		return fmt.Errorf("-artists must be at least 1")
	}
	if *recentFlag < 0 {
		return fmt.Errorf("-recent must be zero or greater")
	}
	if *maxFlag < 0 {
		return fmt.Errorf("-max-records must be zero or greater")
	}
	if *timeoutFlag <= 0 {
		return fmt.Errorf("-timeout must be greater than zero")
	}

	cachePath := strings.TrimSpace(*cacheFlag)
	if cachePath == "" {
		cachePath = filepath.Join(filepath.Dir(*outFlag), "cache.json")
	}

	cache, cacheErr := loadCache(cachePath)
	if cacheErr != nil {
		if *offlineFlag {
			return fmt.Errorf("load -cache %q: %w", cachePath, cacheErr)
		}
		cache = emptyCache()
	}

	tzName := *tzFlag
	if *offlineFlag && !flagWasSet("tz") && strings.TrimSpace(cache.Meta.TZ) != "" {
		tzName = cache.Meta.TZ
	}
	loc, err := time.LoadLocation(tzName)
	if err != nil {
		return fmt.Errorf("invalid -tz %q: %w", tzName, err)
	}

	ctx := context.Background()
	hc := newHTTPClient(*timeoutFlag)

	artDir := strings.TrimSpace(*artworkDir)
	if artDir == "" {
		artDir = filepath.Join(filepath.Dir(*outFlag), "artwork")
	}
	cache.Meta.ArtPrefix = artworkPrefix(filepath.Dir(*outFlag), artDir)

	if *offlineFlag {
		if strings.TrimSpace(cache.Meta.DID) == "" {
			return fmt.Errorf("-offline cache %q has no repo metadata; run once without -offline first", cachePath)
		}
		if !*quietFlag {
			fmt.Fprintf(os.Stderr, "using cached records for %s (synced %s)\n",
				cache.Meta.DID, cache.Meta.SyncedAt.Format(time.RFC3339))
		}
	} else {
		repo := strings.TrimSpace(*repoFlag)
		if strings.TrimSpace(*atFlag) != "" {
			repo, _, err = parseATURI(*atFlag)
			if err != nil {
				return err
			}
		}
		if repo == "" {
			return fmt.Errorf("repo must not be empty")
		}

		did, handle, pds, err := resolveIdentity(ctx, hc, repo, *pdsFlag)
		if err != nil {
			return err
		}
		if !*quietFlag {
			fmt.Fprintf(os.Stderr, "using PDS %s\n", pds)
		}

		fetched, counts, skipped, err := fetchCollections(ctx, hc, pds, did, *maxFlag, *quietFlag)
		if err != nil {
			return err
		}

		cache = mergeFetched(cache, fetched)
		cache.Meta = cacheMeta{
			Handle:      handle,
			DID:         did,
			PDS:         pds,
			TZ:          tzName,
			SyncedAt:    time.Now(),
			Skipped:     skipped,
			Estimated:   fetched.estimated,
			Collections: counts,
		}
		cache.Version = dataCacheVersion

		opts := enrichOptions{
			API:      strings.TrimRight(strings.TrimSpace(*apiFlag), "/"),
			Artwork:  *artworkFlag,
			Refresh:  *metaRefresh,
			ArtRetry: *artworkRetry,
			Quiet:    *quietFlag,
			OutDir:   filepath.Dir(*outFlag),
			ArtDir:   artDir,
		}
		if err := enrichCache(ctx, hc, &cache, opts); err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "metadata: %v\n", err)
			}
		}

		if err := saveCache(cachePath, cache); err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "cache: %v\n", err)
			}
		}
	}

	now := time.Now()
	zoneName, offset := now.In(loc).Zone()
	page := buildPage(cache, pageOptions{
		Top:        *topFlag,
		ArtistTop:  *artistsFlag,
		Recent:     *recentFlag,
		FullLog:    *fullLogFlag,
		Loc:        loc,
		Title:      *titleFlag,
		Now:        now,
		TZLabel:    fmt.Sprintf("%s (UTC%s)", zoneName, formatOffset(offset)),
		ArtEnabled: *artworkFlag || *offlineFlag,
	})

	attachArtistPhotos(ctx, hc, &page, cache.Meta.ArtPrefix, artDir, !*offlineFlag && *artworkFlag)

	if *dynamicTheme && !page.Empty {
		applyTheme(&page, artDir)
	}

	if err := writePage(*outFlag, page); err != nil {
		return err
	}
	if !*quietFlag {
		fmt.Fprintf(os.Stderr, "wrote %s (%d movies, %d episodes, %d ratings)\n",
			*outFlag, len(cache.Movies), len(cache.Episodes), len(cache.Ratings))
	}
	return nil
}

func parseATURI(raw string) (repo, collection string, err error) {
	raw = strings.TrimSpace(raw)
	if !strings.HasPrefix(raw, "at://") {
		return "", "", fmt.Errorf("invalid AT-URI %q: must start with at://", raw)
	}
	parts := strings.Split(strings.TrimPrefix(raw, "at://"), "/")
	if len(parts) < 2 || strings.TrimSpace(parts[0]) == "" || strings.TrimSpace(parts[1]) == "" {
		return "", "", fmt.Errorf("invalid AT-URI %q: expected at://repo/collection", raw)
	}
	return strings.TrimSpace(parts[0]), strings.TrimSpace(parts[1]), nil
}

func formatOffset(offset int) string {
	sign := "+"
	if offset < 0 {
		sign = "-"
		offset = -offset
	}
	return fmt.Sprintf("%s%02d:%02d", sign, offset/3600, (offset%3600)/60)
}

// -----------------------------------------------------------------------------
// Identity
// -----------------------------------------------------------------------------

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

func handleForDID(ctx context.Context, hc *httpClient, did string) string {
	doc, err := fetchDIDDocument(ctx, hc, did)
	if err != nil {
		return ""
	}
	for _, aka := range doc.AlsoKnownAs {
		if strings.HasPrefix(aka, "at://") {
			return strings.TrimPrefix(aka, "at://")
		}
	}
	return ""
}

// -----------------------------------------------------------------------------
// HTTP client
// -----------------------------------------------------------------------------

type httpClient struct {
	client *http.Client
}

func newHTTPClient(timeout time.Duration) *httpClient {
	return &httpClient{client: &http.Client{Timeout: timeout}}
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
	body, _, err := hc.fetch(ctx, rawURL, "application/json", nil)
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

// -----------------------------------------------------------------------------
// AT Protocol collection fetching and record parsing
// -----------------------------------------------------------------------------

type atRecord struct {
	URI   string          `json:"uri"`
	CID   string          `json:"cid"`
	Value json.RawMessage `json:"value"`
}

type atListResponse struct {
	Records []atRecord `json:"records"`
	Cursor  string     `json:"cursor"`
}

func fetchCollection(ctx context.Context, hc *httpClient, pds, repo, collection string, maxRecords int, quiet bool) ([]atRecord, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var (
		out    []atRecord
		cursor string
		seen   = map[string]struct{}{}
	)

	for page := 0; ; page++ {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", collection)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}

		var resp atListResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			return nil, err
		}
		if len(resp.Records) == 0 {
			break
		}

		for _, rec := range resp.Records {
			if rec.URI != "" {
				if _, ok := seen[rec.URI]; ok {
					continue
				}
				seen[rec.URI] = struct{}{}
			}
			out = append(out, rec)
			if maxRecords > 0 && len(out) >= maxRecords {
				break
			}
		}

		if !quiet && (page%5 == 0 || len(resp.Records) < recordsPerPage) {
			fmt.Fprintf(os.Stderr, "  %s: %d records...\n", collection, len(out))
		}
		if maxRecords > 0 && len(out) >= maxRecords {
			break
		}
		if resp.Cursor == "" || resp.Cursor == cursor {
			break
		}
		cursor = resp.Cursor
	}
	return out, nil
}

type fetchedCollections struct {
	movies    []movieWatch
	episodes  []episodeWatch
	ratings   []ratingRecord
	follows   []followRecord
	lists     []listRecord
	listItems []listItemRecord
	profile   profileRecord
	estimated int
	skipped   int
}

func fetchCollections(ctx context.Context, hc *httpClient, pds, did string, maxRecords int, quiet bool) (fetchedCollections, map[string]int, int, error) {
	var fetched fetchedCollections
	counts := map[string]int{}

	for _, collection := range allCollections {
		if !quiet {
			fmt.Fprintf(os.Stderr, "fetching %s\n", collection)
		}
		records, err := fetchCollection(ctx, hc, pds, did, collection, maxRecords, quiet)
		if err != nil {
			return fetched, counts, fetched.skipped, fmt.Errorf("fetch %s: %w", collection, err)
		}
		counts[collection] = len(records)

		for _, rec := range records {
			switch collection {
			case collMovie:
				var v struct {
					MovieID   string `json:"movieId"`
					Source    string `json:"source"`
					CreatedAt string `json:"createdAt"`
					WatchedAt string `json:"watchedAt"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil || strings.TrimSpace(v.MovieID) == "" {
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				watched, ok := parseTime(v.WatchedAt)
				if !ok {
					watched = created
					fetched.estimated++
				}
				if watched.IsZero() {
					fetched.skipped++
					continue
				}
				fetched.movies = append(fetched.movies, movieWatch{
					URI: rec.URI, MovieID: cleanSpace(v.MovieID), Source: cleanSpace(v.Source),
					Watched: watched, Created: created,
				})
			case collEpisode:
				var v struct {
					ShowID        string `json:"showId"`
					Source        string `json:"source"`
					CreatedAt     string `json:"createdAt"`
					WatchedAt     string `json:"watchedAt"`
					SeasonNumber  int    `json:"seasonNumber"`
					EpisodeNumber int    `json:"episodeNumber"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil || strings.TrimSpace(v.ShowID) == "" || v.EpisodeNumber <= 0 {
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				watched, ok := parseTime(v.WatchedAt)
				if !ok {
					watched = created
					fetched.estimated++
				}
				if watched.IsZero() {
					fetched.skipped++
					continue
				}
				fetched.episodes = append(fetched.episodes, episodeWatch{
					URI: rec.URI, ShowID: cleanSpace(v.ShowID), Source: cleanSpace(v.Source),
					Season: v.SeasonNumber, Episode: v.EpisodeNumber,
					Watched: watched, Created: created,
				})
			case collRating:
				var v struct {
					Rating        int    `json:"rating"`
					MediaID       string `json:"mediaId"`
					MediaType     string `json:"mediaType"`
					CreatedAt     string `json:"createdAt"`
					SeasonNumber  int    `json:"seasonNumber"`
					EpisodeNumber int    `json:"episodeNumber"`
				}
				kind := strings.ToLower(cleanSpace(v.MediaType))
				if err := json.Unmarshal(rec.Value, &v); err != nil || strings.TrimSpace(v.MediaID) == "" || v.Rating < 1 || v.Rating > 10 {
					fetched.skipped++
					continue
				}
				kind = strings.ToLower(cleanSpace(v.MediaType))
				switch kind {
				case "movie", "show", "season", "episode":
				default:
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				if created.IsZero() {
					fetched.skipped++
					continue
				}
				fetched.ratings = append(fetched.ratings, ratingRecord{
					URI: rec.URI, Kind: kind, MediaID: cleanSpace(v.MediaID),
					Season: v.SeasonNumber, Episode: v.EpisodeNumber,
					Rating: v.Rating, Created: created,
				})
			case collFollow:
				var v struct {
					SubjectDID string `json:"subjectDid"`
					CreatedAt  string `json:"createdAt"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil || !strings.HasPrefix(strings.TrimSpace(v.SubjectDID), "did:") {
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				fetched.follows = append(fetched.follows, followRecord{
					URI: rec.URI, SubjectDID: cleanSpace(v.SubjectDID), Created: created,
				})
			case collList:
				var v struct {
					Name        string `json:"name"`
					Slug        string `json:"slug"`
					Description string `json:"description"`
					IsDefault   bool   `json:"isDefault"`
					CreatedAt   string `json:"createdAt"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil || cleanSpace(v.Name) == "" {
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				fetched.lists = append(fetched.lists, listRecord{
					URI: rec.URI, RKey: uriRKey(rec.URI), Name: cleanSpace(v.Name), Slug: cleanSpace(v.Slug),
					Description: cleanSpace(v.Description), IsDefault: v.IsDefault, Created: created,
				})
			case collListItem:
				var v struct {
					MediaID       string `json:"mediaId"`
					MediaType     string `json:"mediaType"`
					ListRKey      string `json:"listRkey"`
					SeasonNumber  int    `json:"seasonNumber"`
					EpisodeNumber int    `json:"episodeNumber"`
					CreatedAt     string `json:"createdAt"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil || strings.TrimSpace(v.MediaID) == "" || strings.TrimSpace(v.ListRKey) == "" {
					fetched.skipped++
					continue
				}
				kind := strings.ToLower(cleanSpace(v.MediaType))
				switch kind {
				case "movie", "show", "season", "episode":
				default:
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				fetched.listItems = append(fetched.listItems, listItemRecord{
					URI: rec.URI, ListRKey: cleanSpace(v.ListRKey), MediaID: cleanSpace(v.MediaID),
					Kind: kind, Season: v.SeasonNumber, Episode: v.EpisodeNumber, Created: created,
				})
			case collProfile:
				var v struct {
					DisplayName string `json:"displayName"`
					CreatedAt   string `json:"createdAt"`
					UpdatedAt   string `json:"updatedAt"`
					Avatar      *struct {
						Ref struct {
							Link string `json:"$link"`
						} `json:"ref"`
						MimeType string `json:"mimeType"`
					} `json:"avatar"`
				}
				if err := json.Unmarshal(rec.Value, &v); err != nil {
					fetched.skipped++
					continue
				}
				created, _ := parseTime(v.CreatedAt)
				updated, _ := parseTime(v.UpdatedAt)
				avatarCID, avatarMime := "", ""
				if v.Avatar != nil {
					avatarCID = cleanSpace(v.Avatar.Ref.Link)
					avatarMime = cleanSpace(v.Avatar.MimeType)
				}
				fetched.profile = profileRecord{
					DisplayName: cleanSpace(v.DisplayName),
					AvatarCID:   avatarCID,
					AvatarMime:  avatarMime,
					CreatedAt:   created,
					UpdatedAt:   updated,
				}
			}
		}
	}

	if !quiet {
		fmt.Fprintf(os.Stderr, "fetched %d movies, %d episodes, %d ratings, %d list items, %d follows, %d lists\n",
			len(fetched.movies), len(fetched.episodes), len(fetched.ratings), len(fetched.listItems), len(fetched.follows), len(fetched.lists))
	}

	sort.SliceStable(fetched.listItems, func(i, j int) bool { return fetched.listItems[i].Created.Before(fetched.listItems[j].Created) })
	sort.SliceStable(fetched.movies, func(i, j int) bool { return fetched.movies[i].Watched.Before(fetched.movies[j].Watched) })
	sort.SliceStable(fetched.episodes, func(i, j int) bool { return fetched.episodes[i].Watched.Before(fetched.episodes[j].Watched) })
	sort.SliceStable(fetched.ratings, func(i, j int) bool { return fetched.ratings[i].Created.Before(fetched.ratings[j].Created) })
	sort.SliceStable(fetched.follows, func(i, j int) bool { return fetched.follows[i].Created.Before(fetched.follows[j].Created) })
	sort.SliceStable(fetched.lists, func(i, j int) bool { return fetched.lists[i].Created.Before(fetched.lists[j].Created) })

	return fetched, counts, fetched.skipped, nil
}

func mergeFetched(old dataCache, fetched fetchedCollections) dataCache {
	out := old
	out.Version = dataCacheVersion
	if out.MovieMeta == nil {
		out.MovieMeta = map[string]*movieMeta{}
	}
	if out.ShowMeta == nil {
		out.ShowMeta = map[string]*showMeta{}
	}
	if out.EpisodeMeta == nil {
		out.EpisodeMeta = map[string]*episodeMeta{}
	}
	if out.SeasonCheck == nil {
		out.SeasonCheck = map[string]time.Time{}
	}
	out.Movies = fetched.movies
	out.Episodes = fetched.episodes
	out.Ratings = fetched.ratings
	out.Follows = fetched.follows
	out.Lists = fetched.lists
	out.ListItems = fetched.listItems
	if fetched.profile.DisplayName != "" || !fetched.profile.CreatedAt.IsZero() {
		// Preserve cached avatar fields; the profile record itself is fresh.
		avatar := out.Profile
		out.Profile = fetched.profile
		out.Profile.AvatarFile = avatar.AvatarFile
		out.Profile.AvatarSourceURL = avatar.AvatarSourceURL
		out.Profile.AvatarMissing = avatar.AvatarMissing
		out.Profile.AvatarCheckedAt = avatar.AvatarCheckedAt
	}
	return out
}

func parseTime(value string) (time.Time, bool) {
	value = strings.TrimSpace(value)
	if value == "" {
		return time.Time{}, false
	}
	t, err := time.Parse(time.RFC3339Nano, value)
	if err != nil || t.IsZero() {
		return time.Time{}, false
	}
	return t, true
}

func cleanSpace(s string) string {
	return strings.Join(strings.Fields(strings.TrimSpace(s)), " ")
}

func uriRKey(uri string) string {
	uri = strings.TrimSpace(uri)
	if idx := strings.LastIndex(uri, "/"); idx >= 0 {
		return uri[idx+1:]
	}
	return ""
}

// -----------------------------------------------------------------------------
// JSON cache
// -----------------------------------------------------------------------------

func loadCache(path string) (dataCache, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return emptyCache(), err
	}
	cache := emptyCache()
	if err := json.Unmarshal(data, &cache); err != nil {
		return emptyCache(), fmt.Errorf("decode JSON: %w", err)
	}
	if cache.Version == 0 {
		cache.Version = dataCacheVersion
	}
	if cache.MovieMeta == nil {
		cache.MovieMeta = map[string]*movieMeta{}
	}
	if cache.ShowMeta == nil {
		cache.ShowMeta = map[string]*showMeta{}
	}
	if cache.EpisodeMeta == nil {
		cache.EpisodeMeta = map[string]*episodeMeta{}
	}
	if cache.SeasonCheck == nil {
		cache.SeasonCheck = map[string]time.Time{}
	}
	return cache, nil
}

func saveCache(path string, cache dataCache) error {
	cache.Version = dataCacheVersion
	data, err := json.MarshalIndent(cache, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')

	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".openshelfstats-cache-*.json")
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

func cacheKey(parts ...string) string {
	h := sha256.New()
	for _, part := range parts {
		io.WriteString(h, part)
		io.WriteString(h, "\x00")
	}
	return hex.EncodeToString(h.Sum(nil))[:20]
}
