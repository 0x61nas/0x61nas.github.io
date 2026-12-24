package main

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"
)

func tp(track, artist string, at time.Time, dur float64) Play {
	trackKey := strings.ToLower(track) + "\x00" + strings.ToLower(artist)
	albumKey := "album\x00" + strings.ToLower(artist) + "\x00" + strings.ToLower(track)
	return Play{
		URI:          "at://did:test/fm.teal.feed.play/" + track + "-" + at.Format(time.RFC3339Nano),
		Track:        track,
		ArtistNames:  []string{artist},
		ArtistCredit: artist,
		Album:        "Test Album",
		Release:      "Test Album",
		Duration:     dur,
		Played:       at,
		TrackKey:     trackKey,
		AlbumKey:     albumKey,
	}
}

func TestOnRepeatWindowAndLimit(t *testing.T) {
	loc := time.UTC
	anchor := time.Date(2026, 1, 31, 12, 0, 0, 0, loc)
	cutoff := anchor.Add(-30 * 24 * time.Hour)
	var plays []Play
	for i := 0; i < 100; i++ {
		plays = append(plays, tp("Exact Boundary", "Artist", cutoff, 100))
		plays = append(plays, tp("Too Old", "Artist", cutoff.Add(-time.Second), 100))
	}
	for i := 0; i < 65; i++ {
		name := "Song " + strings.Repeat("x", i%3) + string(rune('A'+i%26)) + string(rune('0'+i/26))
		plays = append(plays, tp(name, "Artist", anchor.Add(-time.Duration(i)*time.Hour), 120))
	}
	got := buildOnRepeat(plays, loc, anchor, onRepeatLimit)
	if len(got) != onRepeatLimit {
		t.Fatalf("limit = %d, want %d", len(got), onRepeatLimit)
	}
	if got[0].Name != "Exact Boundary" {
		t.Fatalf("top track = %q, want Exact Boundary", got[0].Name)
	}
	for _, tr := range got {
		if tr.Name == "Too Old" {
			t.Fatalf("track before the 30-day cutoff was included")
		}
	}
	if got[0].Plays != 100 {
		t.Fatalf("exact boundary plays = %d, want 100", got[0].Plays)
	}
}

func TestRepeatRewindExcludesRecentTracks(t *testing.T) {
	loc := time.UTC
	anchor := time.Date(2026, 2, 1, 12, 0, 0, 0, loc)
	var plays []Play
	for i := 0; i < 10; i++ {
		plays = append(plays, tp("Old Favorite", "Artist", time.Date(2025, 6, 1+i, 10, 0, 0, 0, loc), 180))
		plays = append(plays, tp("Mixed Favorite", "Artist", time.Date(2025, 6, 1+i, 10, 0, 0, 0, loc), 180))
	}
	for i := 0; i < 5; i++ {
		plays = append(plays, tp("Recent Favorite", "Artist", anchor.Add(-48*time.Hour), 180))
	}
	// One recent play removes Mixed Favorite from Repeat Rewind entirely.
	plays = append(plays, tp("Mixed Favorite", "Artist", anchor.Add(-24*time.Hour), 180))

	got := buildRepeatRewind(plays, loc, anchor, repeatRewindLimit)
	names := map[string]bool{}
	for _, tr := range got {
		names[tr.Name] = true
	}
	if !names["Old Favorite"] {
		t.Fatalf("old favorite missing from Repeat Rewind")
	}
	if names["Recent Favorite"] || names["Mixed Favorite"] {
		t.Fatalf("recently played track leaked into Repeat Rewind: %v", names)
	}
}

func TestDaylistDeterministicAndContextual(t *testing.T) {
	loc := time.UTC
	date := time.Date(2026, 1, 5, 0, 0, 0, 0, loc) // Monday
	now := time.Date(2026, 1, 10, 12, 0, 0, 0, loc)
	var plays []Play
	plays = append(plays,
		tp("Day Song", "Artist", time.Date(2026, 1, 5, 9, 0, 0, 0, loc), 180),
		tp("Day Song", "Artist", time.Date(2026, 1, 5, 9, 5, 0, 0, loc), 180),
		tp("Context Song", "Artist", time.Date(2025, 12, 22, 9, 0, 0, 0, loc), 200), // prior Monday morning
		tp("Context Song", "Artist", time.Date(2025, 12, 29, 9, 10, 0, 0, loc), 200),
		tp("Context Song", "Artist", time.Date(2025, 12, 15, 9, 20, 0, 0, loc), 200),
		tp("Recent Song", "Artist", time.Date(2026, 1, 3, 20, 0, 0, 0, loc), 180),
		tp("Future Song", "Artist", time.Date(2026, 1, 6, 9, 0, 0, 0, loc), 180),
	)
	a, ctx := buildDaylist(plays, date, loc, now, daylistLimit)
	b, ctx2 := buildDaylist(plays, date, loc, now, daylistLimit)
	if !reflect.DeepEqual(a, b) {
		t.Fatalf("Daylist output is not deterministic")
	}
	if ctx != ctx2 {
		t.Fatalf("Daylist context is not deterministic: %#v vs %#v", ctx, ctx2)
	}
	if ctx.Label != "Monday Morning" || ctx.DateKey != "2026-01-05" {
		t.Fatalf("context = %#v", ctx)
	}
	if len(a) < 3 || a[0].Name != "Day Song" {
		t.Fatalf("unexpected Daylist ranking: %#v", a[:min(3, len(a))])
	}
	names := map[string]bool{}
	for _, tr := range a {
		names[tr.Name] = true
	}
	if !names["Context Song"] || !names["Recent Song"] {
		t.Fatalf("context/recent favorites missing: %v", names)
	}
	if names["Future Song"] {
		t.Fatalf("future play leaked into historical Daylist")
	}
}

func fixtureGenres(plays []Play) *GenreCache {
	cache := newGenreCache()
	for _, p := range plays {
		if p.Track == "Line\nBreak" {
			cache.Tracks[trackCacheID(p.TrackKey)] = &GenreRecord{Name: p.Track, Genres: []string{"Rock"}, Source: "Jellyfin"}
		}
		if p.Track == "Album Fallback" {
			cache.Albums[albumCacheID(p.AlbumKey)] = &GenreRecord{Name: p.Album, Genres: []string{"Pop"}, Source: "Jellyfin"}
		}
		if p.Track == "Artist Fallback" {
			cache.Artists[artistCacheID(p.ArtistNames[0])] = &GenreRecord{Name: p.ArtistNames[0], Genres: []string{"Jazz"}, Source: "TheAudioDB"}
		}
		if p.Track == "Track One" {
			cache.Tracks[trackCacheID(p.TrackKey)] = &GenreRecord{Name: p.Track, Genres: []string{"Rock"}, Source: "Jellyfin"}
		}
		if p.Track == "Track Two" {
			cache.Albums[albumCacheID(p.AlbumKey)] = &GenreRecord{Name: p.Album, Genres: []string{"Rock"}, Source: "iTunes"}
		}
	}
	return cache
}

func TestGeneratePlaylistsLazyDaylistAndSymlinks(t *testing.T) {
	root := t.TempDir()
	outPath := filepath.Join(root, "index.html")
	playDir := filepath.Join(root, "playlists")
	artDir := filepath.Join(root, "artwork")
	loc := time.UTC
	now := time.Date(2026, 1, 5, 12, 0, 0, 0, loc) // Monday

	plays := []Play{
		tp("Line\nBreak", "Artist A", time.Date(2026, 1, 5, 10, 0, 0, 0, loc), 180),
		tp("Line\nBreak", "Artist A", time.Date(2026, 1, 4, 10, 0, 0, 0, loc), 180),
		tp("Album Fallback", "Artist B", time.Date(2026, 1, 5, 11, 0, 0, 0, loc), 200),
		tp("Artist Fallback", "Artist C", time.Date(2025, 11, 1, 9, 0, 0, 0, loc), 190),
		tp("Old Song", "Artist D", time.Date(2025, 12, 29, 18, 0, 0, 0, loc), 170),
		tp("Track One", "Artist E", time.Date(2026, 1, 3, 9, 0, 0, 0, loc), 160),
		tp("Track Two", "Artist F", time.Date(2026, 1, 2, 9, 0, 0, 0, loc), 150),
	}
	genres := fixtureGenres(plays)
	if err := os.MkdirAll(artDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(artDir, "cover.jpg"), []byte("cover"), 0o644); err != nil {
		t.Fatal(err)
	}
	cfg := playlistConfig{
		OutputPath: outPath,
		Dir:        playDir,
		ArtworkDir: artDir,
		Loc:        loc,
		Now:        now,
		Genres:     genres,
		ArtworkEntries: map[string]artworkEntry{
			plays[0].AlbumKey: {File: "cover.jpg", Source: "Test"},
		},
	}
	res, err := generatePlaylists(plays, cfg)
	if err != nil {
		t.Fatal(err)
	}
	for _, rel := range []string{
		"playlist.css",
		"on-repeat/index.html", "on-repeat/tracks.txt",
		"repeat-rewind/index.html", "repeat-rewind/tracks.txt",
		"daylist/2026-01-05/index.html", "daylist/2026-01-05/tracks.txt",
		"genre/rock/index.html", "genre/rock/tracks.txt",
		"genre/pop/index.html", "genre/pop/tracks.txt",
		"genre/jazz/index.html", "genre/jazz/tracks.txt",
	} {
		if !fileExists(filepath.Join(playDir, filepath.FromSlash(rel))) {
			t.Errorf("missing generated file %s", rel)
		}
	}
	if len(res.Summaries) != 3 {
		t.Fatalf("stable summaries = %d, want 3", len(res.Summaries))
	}
	if len(res.GenrePlaylists) != 3 {
		t.Fatalf("genre summaries = %d, want 3", len(res.GenrePlaylists))
	}

	// Raw text lists have a title and column header followed by
	// pipe-separated Track | Artist | Album rows with embedded newlines collapsed.
	raw, err := os.ReadFile(filepath.Join(playDir, "on-repeat", "tracks.txt"))
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSuffix(string(raw), "\n"), "\n")
	if len(lines) < 3 || lines[0] != "# On Repeat" || lines[1] != "| Track | Artist | Album" {
		t.Fatalf("unexpected raw tracklist header: %q", string(raw))
	}
	if !strings.HasPrefix(lines[2], "| Line Break | ") {
		t.Fatalf("unexpected first raw tracklist row: %q", lines[2])
	}
	if strings.Contains(string(raw), "\n\n") || !strings.HasSuffix(string(raw), "\n") {
		t.Fatalf("raw tracklist has blank lines or missing final newline: %q", string(raw))
	}
	for _, line := range lines[2:] {
		if strings.Count(line, " | ") != 2 {
			t.Fatalf("raw tracklist row does not have track, artist, and album: %q", line)
		}
	}

	// Relative links and artwork paths work from nested playlist pages.
	genreHTML, _ := os.ReadFile(filepath.Join(playDir, "genre", "rock", "index.html"))
	for _, want := range []string{"../../playlist.css", "../../../index.html", "../../../artwork/cover.jpg", "tracks.txt"} {
		if !strings.Contains(string(genreHTML), want) {
			t.Errorf("genre page missing %q", want)
		}
	}
	onRepeatHTML, _ := os.ReadFile(filepath.Join(playDir, "on-repeat", "index.html"))
	for _, want := range []string{"../playlist.css", "../../index.html", "../../artwork/cover.jpg"} {
		if !strings.Contains(string(onRepeatHTML), want) {
			t.Errorf("on-repeat page missing %q", want)
		}
	}

	// Daylist pages resolve the same relative URLs through both their dated
	// path and the daylist/index.html symlink.
	dayHTML, _ := os.ReadFile(filepath.Join(playDir, "daylist", "2026-01-05", "index.html"))
	for _, want := range []string{"../playlist.css", "../home.html", "../artwork/cover.jpg", "tracks.txt"} {
		if !strings.Contains(string(dayHTML), want) {
			t.Errorf("daylist page missing %q", want)
		}
	}
	if _, err := os.Stat(filepath.Join(playDir, "daylist", "2026-01-05", "..", "playlist.css")); err != nil {
		t.Errorf("dated daylist stylesheet does not resolve: %v", err)
	}
	if _, err := os.Stat(filepath.Join(playDir, "daylist", "2026-01-05", "..", "artwork", "cover.jpg")); err != nil {
		t.Errorf("dated daylist artwork does not resolve: %v", err)
	}
	if _, err := os.Lstat(filepath.Join(playDir, "daylist", "2026-01-05", "..", "home.html")); err != nil {
		t.Errorf("dated daylist home link does not exist: %v", err)
	}
	if _, err := os.Stat(filepath.Join(playDir, "playlist.css")); err != nil {
		t.Errorf("symlinked daylist stylesheet does not resolve: %v", err)
	}
	if _, err := os.Stat(filepath.Join(playDir, "artwork", "cover.jpg")); err != nil {
		t.Errorf("symlinked daylist artwork does not resolve: %v", err)
	}
	if _, err := os.Lstat(filepath.Join(playDir, "home.html")); err != nil {
		t.Errorf("symlinked daylist home link does not exist: %v", err)
	}
	if len(res.Summaries) > 2 {
		daySummary := res.Summaries[2]
		if daySummary.URL != "playlists/daylist/index.html" || daySummary.TracksURL != "playlists/daylist/tracks.txt" {
			t.Errorf("daylist summary links = %q, %q", daySummary.URL, daySummary.TracksURL)
		}
		if daySummary.Artwork != "artwork/cover.jpg" {
			t.Errorf("daylist summary artwork = %q", daySummary.Artwork)
		}
	}

	// Latest Daylist symlinks are relative to the destination dated files.
	link, err := os.Readlink(filepath.Join(playDir, "daylist", "index.html"))
	if err != nil {
		t.Fatal(err)
	}
	if link != "2026-01-05/index.html" {
		t.Fatalf("daylist index symlink = %q", link)
	}
	tracksLink, err := os.Readlink(filepath.Join(playDir, "daylist", "tracks.txt"))
	if err != nil {
		t.Fatal(err)
	}
	if tracksLink != "2026-01-05/tracks.txt" {
		t.Fatalf("daylist tracks symlink = %q", tracksLink)
	}
	if len(res.DaylistArchive) != 1 || res.DaylistArchive[0].Date != "2026-01-05" {
		t.Fatalf("archive = %#v", res.DaylistArchive)
	}

	// A normal rerun skips today's existing Daylist page and raw list.
	dayTracksPath := filepath.Join(playDir, "daylist", "2026-01-05", "tracks.txt")
	dayPagePath := filepath.Join(playDir, "daylist", "2026-01-05", "index.html")
	if err := os.WriteFile(dayTracksPath, []byte("KEEP\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(dayPagePath, []byte("SENTINEL\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := generatePlaylists(plays, cfg); err != nil {
		t.Fatal(err)
	}
	if raw, _ := os.ReadFile(dayTracksPath); string(raw) != "KEEP\n" {
		t.Fatalf("existing Daylist tracks.txt was overwritten: %q", string(raw))
	}
	if raw, _ := os.ReadFile(dayPagePath); string(raw) != "SENTINEL\n" {
		t.Fatalf("existing Daylist page was overwritten: %q", string(raw))
	}
	if _, err := os.Stat(filepath.Join(playDir, "daylist", "2025-12-29", "index.html")); err == nil {
		t.Fatalf("default run backfilled a historical Daylist")
	}

	// -daylist-refresh regenerates only today's existing Daylist.
	refreshCfg := cfg
	refreshCfg.RefreshToday = true
	if _, err := generatePlaylists(plays, refreshCfg); err != nil {
		t.Fatal(err)
	}
	if raw, _ := os.ReadFile(dayTracksPath); string(raw) == "KEEP\n" {
		t.Fatalf("daylist-refresh did not overwrite today's tracks.txt")
	}
	if raw, _ := os.ReadFile(dayPagePath); string(raw) == "SENTINEL\n" {
		t.Fatalf("daylist-refresh did not overwrite today's page")
	}

	// -daylist-rebuild-all creates every active historical day plus today.
	rebuildCfg := cfg
	rebuildCfg.RebuildAll = true
	if _, err := generatePlaylists(plays, rebuildCfg); err != nil {
		t.Fatal(err)
	}
	for _, key := range []string{"2025-11-01", "2025-12-29", "2026-01-02", "2026-01-03", "2026-01-04", "2026-01-05"} {
		if !fileExists(filepath.Join(playDir, "daylist", key, "index.html")) {
			t.Errorf("rebuild-all missing Daylist for %s", key)
		}
	}
	link, _ = os.Readlink(filepath.Join(playDir, "daylist", "index.html"))
	if link != "2026-01-05/index.html" {
		t.Fatalf("latest symlink after rebuild = %q", link)
	}
}

func TestGenreMixFallbackAndOfflineCache(t *testing.T) {
	loc := time.UTC
	plays := []Play{
		tp("Track One", "Artist", time.Date(2026, 1, 1, 10, 0, 0, 0, loc), 180),
		tp("Track One", "Artist", time.Date(2026, 1, 2, 10, 0, 0, 0, loc), 180),
		tp("Track Two", "Artist", time.Date(2026, 1, 3, 10, 0, 0, 0, loc), 240),
		tp("Album Fallback", "Artist B", time.Date(2026, 1, 3, 11, 0, 0, 0, loc), 200),
		tp("Artist Fallback", "Artist C", time.Date(2026, 1, 3, 12, 0, 0, 0, loc), 190),
		tp("Unlabeled", "Artist D", time.Date(2026, 1, 3, 13, 0, 0, 0, loc), 150),
	}
	cache := newGenreCache()
	cache.Tracks[trackCacheID(plays[0].TrackKey)] = &GenreRecord{Genres: []string{"Rock"}}
	// Album metadata says Pop, but a track-level label must win.
	cache.Albums[albumCacheID(plays[0].AlbumKey)] = &GenreRecord{Genres: []string{"Pop"}}
	cache.Albums[albumCacheID(plays[2].AlbumKey)] = &GenreRecord{Genres: []string{"Rock"}}
	cache.Albums[albumCacheID(plays[3].AlbumKey)] = &GenreRecord{Genres: []string{"Pop"}}
	cache.Artists[artistCacheID("Artist C")] = &GenreRecord{Genres: []string{"Jazz"}}

	res, err := resolveGenres(t.Context(), nil, genreConfig{Offline: true}, plays, cache)
	if err != nil {
		t.Fatal(err)
	}
	if g, _, _ := res.Entries.GenresFor("", albumCacheID(plays[2].AlbumKey)); len(g) != 1 || g[0] != "Rock" {
		t.Fatalf("album fallback genres = %v", g)
	}
	if g, _, _ := res.Entries.GenresFor("", albumCacheID(plays[3].AlbumKey)); len(g) != 1 || g[0] != "Pop" {
		t.Fatalf("album fallback genres = %v", g)
	}

	mixes := buildGenreMixes(plays, cache, loc, genreMixLimit, genreMixTrackLimit)
	if len(mixes) != 3 {
		t.Fatalf("genre mixes = %d, want 3: %#v", len(mixes), mixes)
	}
	byName := map[string]genrePlaylistData{}
	for _, m := range mixes {
		byName[m.Name] = m
	}
	rock, ok := byName["Rock"]
	if !ok {
		t.Fatalf("missing Rock mix: %#v", byName)
	}
	if len(rock.Tracks) != 2 || rock.Tracks[0].Name != "Track One" {
		t.Fatalf("Rock tracks = %#v", rock.Tracks)
	}
	// Track-level Rock overrides album-level Pop, so Track One is not in Pop.
	pop := byName["Pop"]
	if len(pop.Tracks) != 1 || pop.Tracks[0].Name != "Album Fallback" {
		t.Fatalf("Pop tracks = %#v", pop.Tracks)
	}
	if jazz := byName["Jazz"]; len(jazz.Tracks) != 1 || jazz.Tracks[0].Name != "Artist Fallback" {
		t.Fatalf("Jazz tracks = %#v", jazz.Tracks)
	}
	// Unlabeled track does not appear in any mix.
	for _, m := range mixes {
		for _, tr := range m.Tracks {
			if tr.Name == "Unlabeled" {
				t.Fatalf("unlabeled track appeared in %s", m.Name)
			}
		}
	}
}

func TestGenreMetadataPersistsAndLegacyCacheLoads(t *testing.T) {
	allCache := t.TempDir()
	path := filepath.Join(allCache, "cache.json")
	loc := time.UTC
	plays := []Play{tp("Track", "Artist", time.Date(2026, 1, 1, 10, 0, 0, 0, loc), 180)}
	cache := buildCache(cacheMeta{DID: "did:test", Collection: "fm.teal.feed.play", TZ: "UTC"}, plays, nil, nil, nil, emptyDataCache())
	cache.Genres = newGenreCache()
	cache.Genres.Tracks[trackCacheID(plays[0].TrackKey)] = &GenreRecord{Name: "Track", Genres: []string{"Rock"}, Source: "Jellyfin", CheckedAt: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
	if err := saveDataCache(path, cache); err != nil {
		t.Fatal(err)
	}
	loaded, err := loadDataCache(path)
	if err != nil {
		t.Fatal(err)
	}
	if loaded.Genres == nil {
		t.Fatal("genres were not loaded from cache")
	}
	if g, _, _ := loaded.Genres.GenresFor(trackCacheID(plays[0].TrackKey), "", artistCacheID("Artist")); len(g) != 1 || g[0] != "Rock" {
		t.Fatalf("cached genres = %v", g)
	}

	// Older cache files without a genres section still load cleanly.
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	idx := strings.Index(string(data), `"genres"`)
	if idx < 0 {
		t.Fatal("saved cache has no genres key")
	}
	// Round-trip through a map to drop the key cleanly.
	var raw map[string]any
	if err := json.Unmarshal(data, &raw); err != nil {
		t.Fatal(err)
	}
	delete(raw, "genres")
	legacyPath := filepath.Join(allCache, "legacy.json")
	legacyData, err := json.MarshalIndent(raw, "", "  ")
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(legacyPath, legacyData, 0o644); err != nil {
		t.Fatal(err)
	}
	legacy, err := loadDataCache(legacyPath)
	if err != nil {
		t.Fatal(err)
	}
	if legacy.Genres == nil || len(legacy.Genres.Tracks) != 0 {
		t.Fatalf("legacy cache genres = %#v", legacy.Genres)
	}
	if len(legacy.Plays) != 1 || legacy.Plays[0].Track != "Track" {
		t.Fatalf("legacy cache plays = %#v", legacy.Plays)
	}
}

func TestFormatTracklist(t *testing.T) {
	tracks := []PlaylistTrack{
		{Name: "  Line\r\nBreak  ", Artist: "Artist\nOne", Album: " Album\rTwo "},
		{Name: "Café ☕", Artist: "Ärtist", Album: "Record"},
		{Name: "\n\r\n", Artist: "Ignored", Album: "Ignored"},
		{Name: "Name\tWith\u2028Space", Artist: "Artist Two", Album: "Album Three"},
	}
	got := formatTracklist("On Repeat\nMix", tracks)
	want := "# On Repeat Mix\n| Track | Artist | Album\n| Line Break | Artist One | Album Two\n| Café ☕ | Ärtist | Record\n| Name With Space | Artist Two | Album Three\n"
	if got != want {
		t.Fatalf("formatTracklist = %q, want %q", got, want)
	}
	if got := formatTracklist("", nil); got != "# Playlist\n| Track | Artist | Album\n" {
		t.Fatalf("empty tracklist = %q", got)
	}
}

func TestFormatTracklistDynamicSeparator(t *testing.T) {
	tracks := []PlaylistTrack{
		{Name: "Song | Remix", Artist: "Artist ~ One", Album: "Album ^ Two"},
		{Name: "Plain", Artist: "Artist", Album: "Album"},
	}
	got := formatTracklist("Mix", tracks)
	lines := strings.Split(strings.TrimSuffix(got, "\n"), "\n")
	if len(lines) != 4 {
		t.Fatalf("tracklist lines = %q", lines)
	}
	sep := rune(lines[1][0])
	if sep == '|' {
		t.Fatalf("separator = %q, want a character absent from the playlist text", sep)
	}
	used := "Mix" + tracks[0].Name + tracks[0].Artist + tracks[0].Album + tracks[1].Name + tracks[1].Artist + tracks[1].Album
	if strings.ContainsRune(used, sep) {
		t.Fatalf("separator %q occurs in playlist text", sep)
	}
	wantHeader := string(sep) + " Track " + string(sep) + " Artist " + string(sep) + " Album"
	if lines[1] != wantHeader {
		t.Fatalf("header = %q, want %q", lines[1], wantHeader)
	}
	for _, line := range lines[1:] {
		if !strings.HasPrefix(line, string(sep)+" ") {
			t.Fatalf("row %q does not start with separator %q", line, sep)
		}
	}
}

func TestGenreMixTopGenresAndTrackCap(t *testing.T) {
	loc := time.UTC
	var plays []Play
	cache := newGenreCache()
	for g := 0; g < 14; g++ {
		name := fmt.Sprintf("Genre %02d Song", g)
		p := tp(name, "Artist", time.Date(2026, 1, 1, g, 0, 0, 0, loc), float64((14-g)*100))
		plays = append(plays, p)
		cache.Tracks[trackCacheID(p.TrackKey)] = &GenreRecord{Genres: []string{fmt.Sprintf("Genre %02d", g)}}
	}
	mixes := buildGenreMixes(plays, cache, loc, genreMixLimit, genreMixTrackLimit)
	if len(mixes) != genreMixLimit {
		t.Fatalf("genre mixes = %d, want %d", len(mixes), genreMixLimit)
	}
	if mixes[0].Name != "Genre 00" || mixes[len(mixes)-1].Name != "Genre 11" {
		t.Fatalf("genre ordering = first %q last %q", mixes[0].Name, mixes[len(mixes)-1].Name)
	}
	for _, m := range mixes {
		if m.Name == "Genre 12" || m.Name == "Genre 13" {
			t.Fatalf("low-time genre %q was included", m.Name)
		}
	}

	var many []Play
	hugeCache := newGenreCache()
	for i := 0; i < 55; i++ {
		p := tp(fmt.Sprintf("Huge Track %02d", i), "Artist", time.Date(2026, 1, 2, 0, i, 0, 0, loc), 200)
		many = append(many, p)
		hugeCache.Tracks[trackCacheID(p.TrackKey)] = &GenreRecord{Genres: []string{"Huge"}}
	}
	huge := buildGenreMixes(many, hugeCache, loc, 1, genreMixTrackLimit)
	if len(huge) != 1 || len(huge[0].Tracks) != genreMixTrackLimit || huge[0].TrackCount != genreMixTrackLimit {
		t.Fatalf("genre track cap = %d (count %d), want %d", len(huge[0].Tracks), huge[0].TrackCount, genreMixTrackLimit)
	}
}

func min(a, b int) int {
	if a < b {
		return a
	}
	return b
}
