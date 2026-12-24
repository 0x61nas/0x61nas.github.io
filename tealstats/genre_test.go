package main

import (
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"sort"
	"strconv"
	"sync"
	"testing"
	"time"
)

type fakeJellyfinItem struct {
	ID          string   `json:"Id"`
	Name        string   `json:"Name"`
	Album       string   `json:"Album,omitempty"`
	AlbumArtist string   `json:"AlbumArtist,omitempty"`
	Artists     []string `json:"Artists,omitempty"`
	Genres      []string `json:"Genres,omitempty"`
}

func TestFetchJellyfinGenreLibraryPaginationAndFiltering(t *testing.T) {
	audio := []fakeJellyfinItem{
		{ID: "a0", Name: "No Genre 0", Album: "Album 0", AlbumArtist: "Artist 0", Artists: []string{"Artist 0"}},
		{ID: "a1", Name: "Song 1", Album: "Album 1", AlbumArtist: "Artist 1", Artists: []string{"Artist 1"}, Genres: []string{"Rock"}},
		{ID: "a2", Name: "No Genre 2", Album: "Album 2", AlbumArtist: "Artist 2", Artists: []string{"Artist 2"}},
		{ID: "a3", Name: "Song 3", Album: "Album 3", AlbumArtist: "Artist 3", Artists: []string{"Artist 3"}, Genres: []string{"Pop"}},
		{ID: "a4", Name: "Song 4", Album: "Album 4", AlbumArtist: "Artist 4", Artists: []string{"Artist 4"}, Genres: []string{"Jazz"}},
	}
	albums := []fakeJellyfinItem{
		{ID: "alb1", Name: "Album 1", AlbumArtist: "Artist 1", Genres: []string{"Pop"}},
		{ID: "alb2", Name: "No Genre Album", AlbumArtist: "Artist 2"},
	}
	artists := []fakeJellyfinItem{
		{ID: "art2", Name: "Artist Two", Genres: []string{"Jazz"}},
		{ID: "art3", Name: "No Genre Artist"},
	}

	var startsMu sync.Mutex
	starts := map[string][]int{}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/Items" {
			http.NotFound(w, r)
			return
		}
		typ := r.URL.Query().Get("IncludeItemTypes")
		start, _ := strconv.Atoi(r.URL.Query().Get("StartIndex"))
		startsMu.Lock()
		starts[typ] = append(starts[typ], start)
		startsMu.Unlock()
		var all []fakeJellyfinItem
		switch typ {
		case "Audio":
			all = audio
		case "MusicAlbum":
			all = albums
		case "MusicArtist":
			all = artists
		}
		// Cap responses below the requested Limit to verify offset tracking.
		pageSize := 2
		if start < 0 {
			start = 0
		}
		if start > len(all) {
			start = len(all)
		}
		end := start + pageSize
		if end > len(all) {
			end = len(all)
		}
		resp := struct {
			Items            []fakeJellyfinItem `json:"Items"`
			TotalRecordCount int                `json:"TotalRecordCount"`
		}{Items: all[start:end], TotalRecordCount: len(all)}
		_ = json.NewEncoder(w).Encode(resp)
	}))
	defer srv.Close()

	hc := newHTTPClient(5 * time.Second)
	lib, err := fetchJellyfinGenreLibrary(context.Background(), hc, genreConfig{
		JellyfinURL: srv.URL,
		JellyfinKey: "test-key",
	})
	if err != nil {
		t.Fatal(err)
	}
	// Filtered items must not shift the offsets; the server caps responses at 2.
	wantStarts := []int{0, 2, 4}
	startsMu.Lock()
	gotStarts := append([]int(nil), starts["Audio"]...)
	startsMu.Unlock()
	sort.Ints(gotStarts)
	if len(gotStarts) != len(wantStarts) {
		t.Fatalf("Audio starts = %v, want %v", gotStarts, wantStarts)
	}
	for i := range wantStarts {
		if gotStarts[i] != wantStarts[i] {
			t.Fatalf("Audio starts = %v, want %v", gotStarts, wantStarts)
		}
	}
	if len(lib.audioByTitle) != 3 {
		t.Fatalf("indexed audio titles = %d, want 3", len(lib.audioByTitle))
	}
	for _, name := range []string{"song 1", "song 3", "song 4"} {
		if len(lib.audioByTitle[name]) != 1 {
			t.Errorf("audio %q indexed %d times, want 1", name, len(lib.audioByTitle[name]))
		}
	}
	if _, ok := lib.audioByTitle["no genre 0"]; ok {
		t.Errorf("genreless audio item was indexed")
	}
	if len(lib.albumByTitle["album 1"]) != 1 {
		t.Errorf("album fallback was not indexed")
	}
	if len(lib.artistByName["artist two"]) != 1 {
		t.Errorf("artist fallback was not indexed")
	}

	// Track -> album -> artist match priority.
	tr := genreTrack{Name: "Unknown Song", Artist: "Artist 1", Release: "Album 1", ArtistID: "x"}
	rec, parent, kind := lib.match(tr, time.Now())
	if rec == nil || len(rec.Genres) != 1 || rec.Genres[0] != "Pop" || parent == nil || kind != "album" {
		t.Fatalf("album fallback match = %#v parent=%#v kind=%q", rec, parent, kind)
	}
	tr = genreTrack{Name: "Other Song", Artist: "Artist Two", Release: "Missing Album", ArtistID: "y"}
	rec, parent, kind = lib.match(tr, time.Now())
	if rec == nil || len(rec.Genres) != 1 || rec.Genres[0] != "Jazz" || parent == nil || kind != "artist" {
		t.Fatalf("artist fallback match = %#v parent=%#v kind=%q", rec, parent, kind)
	}
}

func TestGenreProviderRateLimitCooldown(t *testing.T) {
	var hitsMu sync.Mutex
	hits := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		hitsMu.Lock()
		hits++
		hitsMu.Unlock()
		w.Header().Set("Retry-After", "2")
		w.WriteHeader(http.StatusTooManyRequests)
		_, _ = w.Write([]byte(`{"error":"rate limit"}`))
	}))
	defer srv.Close()

	hc := newHTTPClient(5 * time.Second)
	cfg := genreConfig{gate: newGenreProviderGate()}
	var out struct{}
	err := genreFetchJSON(context.Background(), hc, cfg, "iTunes", srv.URL, &out)
	if err == nil {
		t.Fatal("expected 429 error")
	}
	hitsMu.Lock()
	gotHits := hits
	hitsMu.Unlock()
	if gotHits != 1 {
		t.Fatalf("hits = %d, want 1", gotHits)
	}
	err = genreFetchJSON(context.Background(), hc, cfg, "iTunes", srv.URL, &out)
	if !errors.Is(err, errGenreProviderCooling) {
		t.Fatalf("second call error = %v, want cooling sentinel", err)
	}
	hitsMu.Lock()
	gotHits = hits
	hitsMu.Unlock()
	if gotHits != 1 {
		t.Fatalf("cooled provider was requested again (hits = %d)", gotHits)
	}
	if !genreErrorIsTransient(err) {
		t.Fatalf("cooling error should be transient")
	}
}
