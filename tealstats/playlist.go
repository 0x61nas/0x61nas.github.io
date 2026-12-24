package main

import (
	"bytes"
	"fmt"
	"html/template"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
	"unicode"
)

// -----------------------------------------------------------------------------
// Generated playlists
//
// On Repeat, Repeat Rewind, Genre Mixes, and Daylists are all derived from the
// same sorted play history used by the dashboard. Each playlist page is static
// HTML with a sibling tracks.txt listing the playlist title, a column header,
// and one row per track. Rows use a chosen separator that does not occur in the
// playlist text (preferring |), with the separator placed at the start of each
// row.
// Only Daylists live in date-stamped directories; daylist/index.html and
// daylist/tracks.txt are relative symlinks to the newest dated files.
// -----------------------------------------------------------------------------

const (
	onRepeatWindowDays = 30
	onRepeatLimit      = 60
	repeatRewindLimit  = 60
	daylistLimit       = 50
	genreMixLimit      = 12
	genreMixTrackLimit = 50
)

type PlaylistTrack struct {
	Rank      int
	Name      string
	Artist    string
	Album     string
	URL       string
	Artwork   string
	Plays     int
	Time      float64
	TimeLabel string
	Detail    string
	Last      time.Time
	LastLabel string
}

type Playlist struct {
	Kind          string
	Slug          string
	Title         string
	Heading       string
	Eyebrow       string
	Description   string
	DateKey       string
	TrackCount    int
	TotalTime     float64
	TotalTimeText string
	GeneratedText string
	Tracks        []PlaylistTrack
	CSSPath       string
	HomeURL       string
	RawTracksURL  string
	HasArtwork    bool
}

type PlaylistSummary struct {
	Title       string
	Eyebrow     string
	Description string
	URL         string
	TracksURL   string
	Artwork     string
	TrackCount  int
	TotalTime   float64
	Preview     []string
}

type DaylistLink struct {
	Date  string
	Label string
	URL   string
}

type playlistGenerationResult struct {
	Summaries      []PlaylistSummary
	GenrePlaylists []PlaylistSummary
	DaylistArchive []DaylistLink
	DirLabel       string
}

type playlistConfig struct {
	OutputPath     string
	Dir            string
	ArtworkDir     string
	Loc            *time.Location
	Now            time.Time
	RefreshToday   bool
	RebuildAll     bool
	Genres         *GenreCache
	ArtworkEntries map[string]artworkEntry
	LastFMLinks    map[string]string
}

type playlistTrackData struct {
	Key                string
	AlbumKey           string
	Name               string
	Artist             string
	ArtistName         string
	ArtistNames        []string
	Album              string
	Release            string
	Source             string
	SourceURL          string
	TrackLastFM        string
	Plays              int
	Time               float64
	Last               time.Time
	Days               map[string]struct{}
	DayPlays           int
	ContextPlays       int
	SameWeekdayDaypart int
	SameWeekday        int
	SameDaypart        int
	Recent             int
	PriorPlays         int
	Score              float64
	Detail             string
}

func latestPlayTime(plays []Play) time.Time {
	var latest time.Time
	for _, p := range plays {
		if p.Played.After(latest) {
			latest = p.Played
		}
	}
	return latest
}

func newPlaylistTrackData(p Play) *playlistTrackData {
	artist := p.ArtistCredit
	if strings.TrimSpace(artist) == "" {
		if len(p.ArtistNames) > 0 {
			artist = p.ArtistNames[0]
		} else {
			artist = "Unknown artist"
		}
	}
	artistName := artist
	if len(p.ArtistNames) > 0 && strings.TrimSpace(p.ArtistNames[0]) != "" {
		artistName = p.ArtistNames[0]
	}
	release := strings.TrimSpace(p.Release)
	album := strings.TrimSpace(p.Album)
	if album == "" {
		album = release
	}
	return &playlistTrackData{
		Key:         p.TrackKey,
		AlbumKey:    p.AlbumKey,
		Name:        p.Track,
		Artist:      artist,
		ArtistName:  artistName,
		ArtistNames: append([]string(nil), p.ArtistNames...),
		Album:       album,
		Release:     release,
		Source:      p.Source,
		SourceURL:   p.SourceURL,
		TrackLastFM: p.TrackLastFM,
		Days:        map[string]struct{}{},
	}
}

func playlistAccumulator(accs map[string]*playlistTrackData, p Play) *playlistTrackData {
	d := accs[p.TrackKey]
	if d == nil {
		d = newPlaylistTrackData(p)
		accs[p.TrackKey] = d
	}
	if d.Source == "" && p.Source != "" {
		d.Source = p.Source
	}
	if d.SourceURL == "" && p.SourceURL != "" {
		d.SourceURL = p.SourceURL
	}
	if d.TrackLastFM == "" && p.TrackLastFM != "" {
		d.TrackLastFM = p.TrackLastFM
	}
	if len(d.ArtistNames) == 0 && len(p.ArtistNames) > 0 {
		d.ArtistNames = append([]string(nil), p.ArtistNames...)
	}
	if d.Album == "" && p.Album != "" {
		d.Album = p.Album
	}
	if d.Release == "" && p.Release != "" {
		d.Release = p.Release
	}
	return d
}

func addPlayToData(d *playlistTrackData, p Play, loc *time.Location) {
	d.Plays++
	d.Time += p.Duration
	if d.Last.IsZero() || p.Played.After(d.Last) {
		d.Last = p.Played
	}
	if loc != nil {
		local := p.Played.In(loc)
		d.Days[local.Format("2006-01-02")] = struct{}{}
	} else {
		d.Days[p.Played.Format("2006-01-02")] = struct{}{}
	}
}

func buildOnRepeat(plays []Play, loc *time.Location, anchor time.Time, limit int) []playlistTrackData {
	if limit <= 0 {
		limit = onRepeatLimit
	}
	if anchor.IsZero() {
		anchor = latestPlayTime(plays)
	}
	if anchor.IsZero() {
		return nil
	}
	cutoff := anchor.Add(-onRepeatWindowDays * 24 * time.Hour)
	accs := map[string]*playlistTrackData{}
	for _, p := range plays {
		if p.Played.Before(cutoff) || p.Played.After(anchor) {
			continue
		}
		d := playlistAccumulator(accs, p)
		addPlayToData(d, p, loc)
	}
	out := make([]playlistTrackData, 0, len(accs))
	for _, d := range accs {
		d.Detail = fmt.Sprintf("%d plays in 30 days · %d repeat days", d.Plays, len(d.Days))
		out = append(out, *d)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		if len(out[i].Days) != len(out[j].Days) {
			return len(out[i].Days) > len(out[j].Days)
		}
		if out[i].Time != out[j].Time {
			return out[i].Time > out[j].Time
		}
		if !out[i].Last.Equal(out[j].Last) {
			return out[i].Last.After(out[j].Last)
		}
		if strings.ToLower(out[i].Name) != strings.ToLower(out[j].Name) {
			return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name)
		}
		return out[i].Artist < out[j].Artist
	})
	if len(out) > limit {
		out = out[:limit]
	}
	return out
}

func buildRepeatRewind(plays []Play, loc *time.Location, anchor time.Time, limit int) []playlistTrackData {
	if limit <= 0 {
		limit = repeatRewindLimit
	}
	if anchor.IsZero() {
		anchor = latestPlayTime(plays)
	}
	if anchor.IsZero() {
		return nil
	}
	cutoff := anchor.Add(-onRepeatWindowDays * 24 * time.Hour)
	recent := map[string]struct{}{}
	for _, p := range plays {
		if !p.Played.Before(cutoff) && !p.Played.After(anchor) {
			recent[p.TrackKey] = struct{}{}
		}
	}
	accs := map[string]*playlistTrackData{}
	for _, p := range plays {
		if !p.Played.Before(cutoff) || p.Played.After(anchor) {
			continue
		}
		if _, ok := recent[p.TrackKey]; ok {
			continue
		}
		d := playlistAccumulator(accs, p)
		addPlayToData(d, p, loc)
	}
	out := make([]playlistTrackData, 0, len(accs))
	for _, d := range accs {
		d.Detail = fmt.Sprintf("%d all-time plays · %d repeat days", d.Plays, len(d.Days))
		out = append(out, *d)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		if len(out[i].Days) != len(out[j].Days) {
			return len(out[i].Days) > len(out[j].Days)
		}
		if out[i].Time != out[j].Time {
			return out[i].Time > out[j].Time
		}
		if !out[i].Last.Equal(out[j].Last) {
			return out[i].Last.After(out[j].Last)
		}
		if strings.ToLower(out[i].Name) != strings.ToLower(out[j].Name) {
			return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name)
		}
		return out[i].Artist < out[j].Artist
	})
	if len(out) > limit {
		out = out[:limit]
	}
	return out
}

type daylistContext struct {
	DateKey string
	Weekday string
	Hour    int
	Part    string
	Label   string
}

func daylistDaypart(hour int) (key, label string) {
	switch {
	case hour >= 5 && hour < 12:
		return "morning", "Morning"
	case hour >= 12 && hour < 17:
		return "afternoon", "Afternoon"
	case hour >= 17 && hour < 22:
		return "evening", "Evening"
	default:
		return "late-night", "Late Night"
	}
}

func buildDaylist(plays []Play, date time.Time, loc *time.Location, now time.Time, limit int) ([]playlistTrackData, daylistContext) {
	if limit <= 0 {
		limit = daylistLimit
	}
	dateStart := time.Date(date.Year(), date.Month(), date.Day(), 0, 0, 0, 0, loc)
	dateEnd := dateStart.AddDate(0, 0, 1)
	dateKey := dateStart.Format("2006-01-02")
	weekday := dateStart.Weekday()
	ctx := daylistContext{DateKey: dateKey, Weekday: weekday.String()}

	type aggregates struct {
		track    *playlistTrackData
		prior    int
		totalSec float64
	}
	accs := map[string]*aggregates{}
	get := func(p Play) *aggregates {
		a := accs[p.TrackKey]
		if a == nil {
			a = &aggregates{track: newPlaylistTrackData(p)}
			accs[p.TrackKey] = a
		}
		return a
	}

	var anchorHour int
	var haveAnchor bool
	var latestPrior time.Time
	var latestDay time.Time

	recentCutoff := dateStart.Add(-30 * 24 * time.Hour)
	for _, p := range plays {
		if !now.IsZero() && p.Played.After(now) {
			continue
		}
		local := p.Played.In(loc)
		if !p.Played.Before(dateStart) && p.Played.Before(dateEnd) {
			a := get(p)
			a.track.DayPlays++
			a.totalSec += p.Duration
			if a.track.Last.IsZero() || p.Played.After(a.track.Last) {
				a.track.Last = p.Played
			}
			a.track.Days[local.Format("2006-01-02")] = struct{}{}
			if latestDay.IsZero() || p.Played.After(latestDay) {
				latestDay = p.Played
				anchorHour = local.Hour()
				haveAnchor = true
			}
			continue
		}
		if !p.Played.Before(dateStart) {
			continue
		}
		if latestPrior.IsZero() || p.Played.After(latestPrior) {
			latestPrior = p.Played
		}
	}
	if !haveAnchor && !now.IsZero() {
		nowLocal := now.In(loc)
		if nowLocal.Year() == dateStart.Year() && nowLocal.YearDay() == dateStart.YearDay() {
			anchorHour = nowLocal.Hour()
			haveAnchor = true
		}
	}
	if !haveAnchor && !latestPrior.IsZero() {
		anchorHour = latestPrior.In(loc).Hour()
		haveAnchor = true
	}
	if !haveAnchor {
		anchorHour = 12
	}
	_, part := daylistDaypart(anchorHour)
	ctx.Hour = anchorHour
	ctx.Part = part
	ctx.Label = weekday.String() + " " + part

	anchorPartKey, _ := daylistDaypart(anchorHour)
	for _, p := range plays {
		if !now.IsZero() && p.Played.After(now) {
			continue
		}
		if !p.Played.Before(dateStart) {
			continue
		}
		local := p.Played.In(loc)
		a := get(p)
		a.prior++
		a.totalSec += p.Duration
		if a.track.Last.IsZero() || p.Played.After(a.track.Last) {
			a.track.Last = p.Played
		}
		a.track.Days[local.Format("2006-01-02")] = struct{}{}
		partKey, _ := daylistDaypart(local.Hour())
		sameWeekday := local.Weekday() == weekday
		samePart := partKey == anchorPartKey
		if sameWeekday && samePart {
			a.track.SameWeekdayDaypart++
		}
		if sameWeekday {
			a.track.SameWeekday++
		}
		if samePart {
			a.track.SameDaypart++
		}
		if !p.Played.Before(recentCutoff) {
			a.track.Recent++
		}
	}

	out := make([]playlistTrackData, 0, len(accs))
	scoreCap := func(v, cap int) float64 {
		if v > cap {
			return float64(cap)
		}
		return float64(v)
	}
	for _, a := range accs {
		d := a.track
		d.Plays = d.DayPlays + a.prior
		d.Time = a.totalSec
		if d.Last.IsZero() {
			d.Last = latestPrior
		}
		d.PriorPlays = a.prior
		d.Score = 18*float64(d.DayPlays) +
			4*scoreCap(d.SameWeekdayDaypart, 6) +
			1.5*scoreCap(d.SameWeekday, 10) +
			1.5*scoreCap(d.SameDaypart, 10) +
			2.2*scoreCap(d.Recent, 8) +
			0.08*math.Sqrt(float64(a.prior))
		d.ContextPlays = d.SameWeekdayDaypart
		if d.ContextPlays == 0 {
			d.ContextPlays = d.SameWeekday
		}
		if d.ContextPlays == 0 {
			d.ContextPlays = d.SameDaypart
		}
		if d.ContextPlays == 0 {
			d.ContextPlays = d.Recent
		}
		switch {
		case d.DayPlays > 0 && d.ContextPlays > 0:
			d.Detail = fmt.Sprintf("%d on this day · %d context plays", d.DayPlays, d.ContextPlays)
		case d.DayPlays > 0:
			d.Detail = fmt.Sprintf("%d plays on this day", d.DayPlays)
		default:
			d.Detail = fmt.Sprintf("%d context plays", d.ContextPlays)
		}
		out = append(out, *d)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Score != out[j].Score {
			return out[i].Score > out[j].Score
		}
		if out[i].DayPlays != out[j].DayPlays {
			return out[i].DayPlays > out[j].DayPlays
		}
		if out[i].SameWeekdayDaypart != out[j].SameWeekdayDaypart {
			return out[i].SameWeekdayDaypart > out[j].SameWeekdayDaypart
		}
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		if out[i].Time != out[j].Time {
			return out[i].Time > out[j].Time
		}
		if strings.ToLower(out[i].Name) != strings.ToLower(out[j].Name) {
			return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name)
		}
		return out[i].Artist < out[j].Artist
	})
	if len(out) > limit {
		out = out[:limit]
	}
	return out, ctx
}

type genrePlaylistData struct {
	Name        string
	Slug        string
	Description string
	TrackCount  int
	TotalTime   float64
	Tracks      []playlistTrackData
}

func genreSlug(name string) string {
	norm := normalizeArtName(name)
	if norm == "" {
		return "genre"
	}
	return strings.ReplaceAll(norm, " ", "-")
}

func buildGenreMixes(plays []Play, genres *GenreCache, loc *time.Location, maxGenres, trackLimit int) []genrePlaylistData {
	if genres == nil || len(plays) == 0 {
		return nil
	}
	if maxGenres <= 0 {
		maxGenres = genreMixLimit
	}
	if trackLimit <= 0 {
		trackLimit = genreMixTrackLimit
	}
	all := map[string]*playlistTrackData{}
	for _, p := range plays {
		d := playlistAccumulator(all, p)
		addPlayToData(d, p, loc)
	}

	type genreAgg struct {
		name   string
		tracks map[string]*playlistTrackData
		plays  int
		time   float64
	}
	byGenre := map[string]*genreAgg{}
	for key, d := range all {
		artistIDs := genreArtistIDs(d.ArtistNames, d.ArtistName)
		labels, _, _ := genres.GenresFor(trackCacheID(key), albumCacheID(d.AlbumKey), artistIDs...)
		for _, label := range cleanGenreList(labels) {
			lower := strings.ToLower(label)
			g := byGenre[lower]
			if g == nil {
				g = &genreAgg{name: label, tracks: map[string]*playlistTrackData{}}
				byGenre[lower] = g
			}
			if _, exists := g.tracks[key]; exists {
				continue
			}
			cp := *d
			g.tracks[key] = &cp
			g.plays += d.Plays
			g.time += d.Time
		}
	}
	list := make([]*genreAgg, 0, len(byGenre))
	for _, g := range byGenre {
		if len(g.tracks) == 0 {
			continue
		}
		list = append(list, g)
	}
	sort.SliceStable(list, func(i, j int) bool {
		if list[i].time != list[j].time {
			return list[i].time > list[j].time
		}
		if list[i].plays != list[j].plays {
			return list[i].plays > list[j].plays
		}
		return strings.ToLower(list[i].name) < strings.ToLower(list[j].name)
	})
	if len(list) > maxGenres {
		list = list[:maxGenres]
	}
	usedSlugs := map[string]bool{}
	out := make([]genrePlaylistData, 0, len(list))
	for _, g := range list {
		tracks := make([]playlistTrackData, 0, len(g.tracks))
		for _, d := range g.tracks {
			d.Detail = fmt.Sprintf("%d total plays", d.Plays)
			tracks = append(tracks, *d)
		}
		sort.SliceStable(tracks, func(i, j int) bool {
			if tracks[i].Plays != tracks[j].Plays {
				return tracks[i].Plays > tracks[j].Plays
			}
			if tracks[i].Time != tracks[j].Time {
				return tracks[i].Time > tracks[j].Time
			}
			if !tracks[i].Last.Equal(tracks[j].Last) {
				return tracks[i].Last.After(tracks[j].Last)
			}
			if strings.ToLower(tracks[i].Name) != strings.ToLower(tracks[j].Name) {
				return strings.ToLower(tracks[i].Name) < strings.ToLower(tracks[j].Name)
			}
			return tracks[i].Artist < tracks[j].Artist
		})
		if len(tracks) > trackLimit {
			tracks = tracks[:trackLimit]
		}
		slug := genreSlug(g.name)
		if usedSlugs[slug] {
			base := slug
			for n := 2; ; n++ {
				candidate := fmt.Sprintf("%s-%d", base, n)
				if !usedSlugs[candidate] {
					slug = candidate
					break
				}
			}
		}
		usedSlugs[slug] = true
		total := 0.0
		for _, t := range tracks {
			total += t.Time
		}
		out = append(out, genrePlaylistData{
			Name:        g.name,
			Slug:        slug,
			Description: fmt.Sprintf("Top tracks tagged %s by plays and listening time.", g.name),
			TrackCount:  len(tracks),
			TotalTime:   total,
			Tracks:      tracks,
		})
	}
	return out
}

func relURL(fromDir, target string) string {
	rel, err := filepath.Rel(fromDir, target)
	if err != nil {
		return filepath.ToSlash(target)
	}
	return filepath.ToSlash(rel)
}

func artworkFileFor(entries map[string]artworkEntry, albumKey, trackKey string) string {
	if e, ok := entries[albumKey]; ok && e.File != "" {
		return e.File
	}
	if e, ok := entries[trackKey]; ok && e.File != "" {
		return e.File
	}
	return ""
}

func playlistArtworkURL(pageDir, artDir string, entries map[string]artworkEntry, albumKey, trackKey string) string {
	file := artworkFileFor(entries, albumKey, trackKey)
	if file == "" || strings.TrimSpace(artDir) == "" {
		return ""
	}
	return relURL(pageDir, filepath.Join(artDir, file))
}

func playlistTrackURL(d *playlistTrackData, links map[string]string) string {
	if strings.EqualFold(d.Source, "youtube") && strings.TrimSpace(d.SourceURL) != "" {
		return d.SourceURL
	}
	if strings.TrimSpace(d.TrackLastFM) != "" {
		return d.TrackLastFM
	}
	if links != nil {
		for _, artist := range []string{d.ArtistName, d.Artist} {
			if u := links[lastfmTrackKey(artist, d.Release, d.Name)]; u != "" {
				return u
			}
		}
	}
	return ""
}

func convertPlaylistTracks(data []playlistTrackData, pageDir, artDir string, entries map[string]artworkEntry, links map[string]string, loc *time.Location) []PlaylistTrack {
	out := make([]PlaylistTrack, 0, len(data))
	for i := range data {
		d := &data[i]
		art := playlistArtworkURL(pageDir, artDir, entries, d.AlbumKey, d.Key)
		out = append(out, PlaylistTrack{
			Rank:      i + 1,
			Name:      d.Name,
			Artist:    d.Artist,
			Album:     d.Album,
			URL:       playlistTrackURL(d, links),
			Artwork:   art,
			Plays:     d.Plays,
			Time:      d.Time,
			TimeLabel: fmtDuration(d.Time),
			Detail:    d.Detail,
			Last:      d.Last,
			LastLabel: formatDate(d.Last, loc),
		})
	}
	return out
}

func cleanTracklistField(value string) string {
	return cleanSpace(strings.NewReplacer("\r\n", " ", "\n", " ", "\r", " ").Replace(value))
}

var tracklistSeparatorCandidates = []rune{
	'|', '~', '^', ';', ':', ',', '!', '?', '@', '$', '%', '&', '*', '+', '=',
	'/', '\\', '<', '>', '_', '-', '¦', '§', '±', '¤', '•', '‡', '†', '¬',
	'`', '"', '\'', '[', ']', '(', ')', '{', '}',
}

func chooseTracklistSeparator(title string, tracks []PlaylistTrack) rune {
	used := map[rune]struct{}{}
	add := func(value string) {
		for _, r := range value {
			used[r] = struct{}{}
		}
	}
	add(title)
	for _, t := range tracks {
		add(cleanTracklistField(t.Name))
		add(cleanTracklistField(t.Artist))
		add(cleanTracklistField(t.Album))
	}
	for _, r := range tracklistSeparatorCandidates {
		if _, ok := used[r]; !ok {
			return r
		}
	}
	for r := rune(0x21); r <= 0x7e; r++ {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			continue
		}
		if _, ok := used[r]; !ok {
			return r
		}
	}
	for r := rune(0xa1); r <= unicode.MaxRune; r++ {
		if r >= 0xD800 && r <= 0xDFFF {
			continue
		}
		if !unicode.IsPunct(r) && !unicode.IsSymbol(r) {
			continue
		}
		if _, ok := used[r]; !ok {
			return r
		}
	}
	return '|'
}

func formatTracklist(title string, tracks []PlaylistTrack) string {
	title = cleanTracklistField(title)
	if title == "" {
		title = "Playlist"
	}
	sep := chooseTracklistSeparator(title, tracks)
	sepText := string(sep)
	row := func(fields ...string) string {
		cleaned := make([]string, len(fields))
		for i, field := range fields {
			cleaned[i] = cleanTracklistField(field)
		}
		return sepText + " " + strings.Join(cleaned, " "+sepText+" ")
	}
	lines := []string{
		"# " + title,
		row("Track", "Artist", "Album"),
	}
	for _, t := range tracks {
		if cleanTracklistField(t.Name) == "" {
			continue
		}
		lines = append(lines, row(t.Name, t.Artist, t.Album))
	}
	return strings.Join(lines, "\n") + "\n"
}

func writePlaylistPage(pl Playlist, pagePath string) error {
	fm := template.FuncMap{
		"num": comma,
		"dur": fmtDuration,
	}
	tmpl, err := template.New("playlist_template.html").Funcs(fm).ParseFS(templateFS, "playlist_template.html")
	if err != nil {
		return fmt.Errorf("parse playlist template: %w", err)
	}
	var buf bytes.Buffer
	if err := tmpl.ExecuteTemplate(&buf, "playlist_template.html", pl); err != nil {
		return fmt.Errorf("render playlist template: %w", err)
	}
	if err := writeFileAtomic(pagePath, buf.Bytes(), 0o644); err != nil {
		return fmt.Errorf("write playlist page: %w", err)
	}
	tracksPath := filepath.Join(filepath.Dir(pagePath), "tracks.txt")
	if err := writeFileAtomic(tracksPath, []byte(formatTracklist(pl.Title, pl.Tracks)), 0o644); err != nil {
		return fmt.Errorf("write playlist tracklist: %w", err)
	}
	return nil
}

func makePlaylist(kind, slug, title, heading, eyebrow, description string, data []playlistTrackData, pagePath, linkDir string, cfg playlistConfig) Playlist {
	pageDir := filepath.Dir(pagePath)
	if linkDir == "" {
		linkDir = pageDir
	}
	tracks := convertPlaylistTracks(data, linkDir, cfg.ArtworkDir, cfg.ArtworkEntries, cfg.LastFMLinks, cfg.Loc)
	total := 0.0
	hasArt := false
	for _, t := range tracks {
		total += t.Time
		if t.Artwork != "" {
			hasArt = true
		}
	}
	homeURL := ""
	if cfg.OutputPath != "" {
		homeURL = relURL(linkDir, cfg.OutputPath)
	}
	pl := Playlist{
		Kind:          kind,
		Slug:          slug,
		Title:         title,
		Heading:       heading,
		Eyebrow:       eyebrow,
		Description:   description,
		TrackCount:    len(tracks),
		TotalTime:     total,
		TotalTimeText: fmtDuration(total),
		GeneratedText: formatDateTime(cfg.Now, cfg.Loc),
		Tracks:        tracks,
		CSSPath:       relURL(linkDir, filepath.Join(cfg.Dir, "playlist.css")),
		HomeURL:       homeURL,
		RawTracksURL:  "tracks.txt",
		HasArtwork:    hasArt,
	}
	return pl
}

func summarizePlaylist(pl Playlist, outDir, pagePath, tracksPath string, data []playlistTrackData, cfg playlistConfig) PlaylistSummary {
	preview := make([]string, 0, 3)
	for i := 0; i < len(data) && i < 3; i++ {
		if cleanSpace(data[i].Name) != "" {
			preview = append(preview, data[i].Name)
		}
	}
	art := ""
	for i := 0; i < len(data); i++ {
		art = playlistArtworkURL(outDir, cfg.ArtworkDir, cfg.ArtworkEntries, data[i].AlbumKey, data[i].Key)
		if art != "" {
			break
		}
	}
	return PlaylistSummary{
		Title:       pl.Title,
		Eyebrow:     pl.Eyebrow,
		Description: pl.Description,
		URL:         relURL(outDir, pagePath),
		TracksURL:   relURL(outDir, tracksPath),
		Artwork:     art,
		TrackCount:  pl.TrackCount,
		TotalTime:   pl.TotalTime,
		Preview:     preview,
	}
}

func existingDaylistDates(daylistDir string, loc *time.Location) []string {
	entries, err := os.ReadDir(daylistDir)
	if err != nil {
		return nil
	}
	var dates []string
	for _, e := range entries {
		if !e.IsDir() {
			continue
		}
		name := e.Name()
		if len(name) != 10 {
			continue
		}
		if _, err := time.ParseInLocation("2006-01-02", name, loc); err != nil {
			continue
		}
		if fileExists(filepath.Join(daylistDir, name, "index.html")) {
			dates = append(dates, name)
		}
	}
	sort.Strings(dates)
	return dates
}

func updateSymlinkAtomic(linkPath, target string) error {
	dir := filepath.Dir(linkPath)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".tealstats-link-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	if err := tmp.Close(); err != nil {
		os.Remove(tmpName)
		return err
	}
	if err := os.Remove(tmpName); err != nil {
		return err
	}
	if err := os.Symlink(filepath.ToSlash(target), tmpName); err != nil {
		return err
	}
	if err := os.Rename(tmpName, linkPath); err != nil {
		os.Remove(tmpName)
		return err
	}
	return nil
}

func ensureRelativeSymlink(linkPath, target string) error {
	absLink, err := filepath.Abs(linkPath)
	if err != nil {
		absLink = linkPath
	}
	absTarget, err := filepath.Abs(target)
	if err != nil {
		absTarget = target
	}
	if filepath.Clean(absLink) == filepath.Clean(absTarget) {
		return nil
	}
	rel, err := filepath.Rel(filepath.Dir(absLink), absTarget)
	if err != nil {
		rel = absTarget
	}
	return updateSymlinkAtomic(absLink, filepath.ToSlash(rel))
}

func generatePlaylists(plays []Play, cfg playlistConfig) (playlistGenerationResult, error) {
	result := playlistGenerationResult{DirLabel: filepath.ToSlash(cfg.Dir)}
	if cfg.Now.IsZero() {
		cfg.Now = time.Now()
	}
	if cfg.Loc == nil {
		cfg.Loc = time.Local
	}
	outDir, err := filepath.Abs(filepath.Dir(cfg.OutputPath))
	if err != nil {
		outDir = filepath.Dir(cfg.OutputPath)
	}
	playDir, err := filepath.Abs(cfg.Dir)
	if err != nil {
		playDir = cfg.Dir
	}
	cfg.Dir = playDir
	if cfg.OutputPath != "" {
		if abs, err := filepath.Abs(cfg.OutputPath); err == nil {
			cfg.OutputPath = abs
		}
	}
	if cfg.ArtworkDir != "" {
		if abs, err := filepath.Abs(cfg.ArtworkDir); err == nil {
			cfg.ArtworkDir = abs
		}
	}
	if err := os.MkdirAll(playDir, 0o755); err != nil {
		return result, fmt.Errorf("create playlists directory: %w", err)
	}
	css, err := templateFS.ReadFile("playlist.css")
	if err != nil {
		return result, fmt.Errorf("read playlist stylesheet: %w", err)
	}
	if err := writeFileAtomic(filepath.Join(playDir, "playlist.css"), css, 0o644); err != nil {
		return result, fmt.Errorf("write playlist stylesheet: %w", err)
	}

	anchor := latestPlayTime(plays)
	recentDate := ""
	if !anchor.IsZero() {
		recentDate = formatDate(anchor, cfg.Loc)
	}

	writeAndSummarize := func(kind, slug, title, heading, eyebrow, description string, data []playlistTrackData, pagePath string) (PlaylistSummary, error) {
		pl := makePlaylist(kind, slug, title, heading, eyebrow, description, data, pagePath, "", cfg)
		if err := writePlaylistPage(pl, pagePath); err != nil {
			return PlaylistSummary{}, err
		}
		tracksPath := filepath.Join(filepath.Dir(pagePath), "tracks.txt")
		return summarizePlaylist(pl, outDir, pagePath, tracksPath, data, cfg), nil
	}

	// Stable playlists: On Repeat and Repeat Rewind are regenerated every run.
	onRepeatDesc := "The most repeated tracks from the last 30 days of listening."
	if recentDate != "" {
		onRepeatDesc = fmt.Sprintf("The most repeated tracks from the last 30 days of listening, through %s.", recentDate)
	}
	onRepeatData := buildOnRepeat(plays, cfg.Loc, anchor, onRepeatLimit)
	onRepeatPath := filepath.Join(playDir, "on-repeat", "index.html")
	onRepeatSummary, err := writeAndSummarize("on-repeat", "on-repeat", "On Repeat", "On Repeat", "Playlist · Last 30 days", onRepeatDesc, onRepeatData, onRepeatPath)
	if err != nil {
		return result, err
	}
	result.Summaries = append(result.Summaries, onRepeatSummary)

	rewindData := buildRepeatRewind(plays, cfg.Loc, anchor, repeatRewindLimit)
	rewindPath := filepath.Join(playDir, "repeat-rewind", "index.html")
	rewindSummary, err := writeAndSummarize("repeat-rewind", "repeat-rewind", "Repeat Rewind", "Repeat Rewind", "Playlist · Past favorites", "Past favorites ranked across your listening history before the last 30 days.", rewindData, rewindPath)
	if err != nil {
		return result, err
	}
	result.Summaries = append(result.Summaries, rewindSummary)

	// Daylists are generated only for the current day unless it already exists.
	daylistDir := filepath.Join(playDir, "daylist")
	if err := os.MkdirAll(daylistDir, 0o755); err != nil {
		return result, fmt.Errorf("create daylist directory: %w", err)
	}
	// Daylist pages are reachable both at their dated paths and through the
	// daylist/index.html symlink. Relative links are written for the symlink
	// path and these small aliases make the dated paths resolve to the same
	// stylesheet, artwork, and dashboard.
	if err := writeFileAtomic(filepath.Join(daylistDir, "playlist.css"), css, 0o644); err != nil {
		return result, fmt.Errorf("write daylist stylesheet: %w", err)
	}
	if cfg.OutputPath != "" {
		if err := ensureRelativeSymlink(filepath.Join(playDir, "home.html"), cfg.OutputPath); err != nil {
			return result, fmt.Errorf("link playlist home: %w", err)
		}
		if err := ensureRelativeSymlink(filepath.Join(daylistDir, "home.html"), cfg.OutputPath); err != nil {
			return result, fmt.Errorf("link daylist home: %w", err)
		}
	}
	if cfg.ArtworkDir != "" {
		artAlias := filepath.Join(playDir, "artwork")
		if err := ensureRelativeSymlink(artAlias, cfg.ArtworkDir); err != nil {
			return result, fmt.Errorf("link playlist artwork: %w", err)
		}
		if err := ensureRelativeSymlink(filepath.Join(daylistDir, "artwork"), artAlias); err != nil {
			return result, fmt.Errorf("link daylist artwork: %w", err)
		}
	}
	nowLocal := cfg.Now.In(cfg.Loc)
	today := time.Date(nowLocal.Year(), nowLocal.Month(), nowLocal.Day(), 0, 0, 0, 0, cfg.Loc)
	todayKey := today.Format("2006-01-02")
	var datesToGenerate []string
	if cfg.RebuildAll {
		seen := map[string]struct{}{}
		for _, p := range plays {
			if p.Played.After(cfg.Now) {
				continue
			}
			key := p.Played.In(cfg.Loc).Format("2006-01-02")
			if _, ok := seen[key]; !ok {
				seen[key] = struct{}{}
				datesToGenerate = append(datesToGenerate, key)
			}
		}
		if _, ok := seen[todayKey]; !ok {
			datesToGenerate = append(datesToGenerate, todayKey)
		}
		sort.Strings(datesToGenerate)
	} else {
		todayPage := filepath.Join(daylistDir, todayKey, "index.html")
		if !fileExists(todayPage) || cfg.RefreshToday {
			datesToGenerate = append(datesToGenerate, todayKey)
		}
	}

	for _, key := range datesToGenerate {
		date, err := time.ParseInLocation("2006-01-02", key, cfg.Loc)
		if err != nil {
			continue
		}
		data, ctx := buildDaylist(plays, date, cfg.Loc, cfg.Now, daylistLimit)
		pageDir := filepath.Join(daylistDir, key)
		pagePath := filepath.Join(pageDir, "index.html")
		title := fmt.Sprintf("Daylist — %s · %s", ctx.Label, formatDate(date, cfg.Loc))
		heading := ctx.Label
		eyebrow := "Daylist · " + key
		description := fmt.Sprintf("A contextual mix for %s %s, blending that day's plays with tracks you favor at this weekday and time of day.", ctx.Weekday, strings.ToLower(ctx.Part))
		dayCfg := cfg
		if cfg.ArtworkDir != "" {
			dayCfg.ArtworkDir = filepath.Join(playDir, "artwork")
		}
		pl := makePlaylist("daylist", "daylist", title, heading, eyebrow, description, data, pagePath, daylistDir, dayCfg)
		if cfg.OutputPath != "" {
			pl.HomeURL = "../home.html"
		}
		pl.DateKey = key
		if err := writePlaylistPage(pl, pagePath); err != nil {
			return result, err
		}
	}

	// Update both latest symlinks from whatever dated pages exist on disk.
	existingDates := existingDaylistDates(daylistDir, cfg.Loc)
	latestDateKey := ""
	if len(existingDates) > 0 {
		latestDateKey = existingDates[len(existingDates)-1]
		if err := updateSymlinkAtomic(filepath.Join(daylistDir, "index.html"), filepath.ToSlash(filepath.Join(latestDateKey, "index.html"))); err != nil {
			return result, fmt.Errorf("update daylist latest symlink: %w", err)
		}
		latestTracks := filepath.Join(daylistDir, latestDateKey, "tracks.txt")
		if fileExists(latestTracks) {
			if err := updateSymlinkAtomic(filepath.Join(daylistDir, "tracks.txt"), filepath.ToSlash(filepath.Join(latestDateKey, "tracks.txt"))); err != nil {
				return result, fmt.Errorf("update daylist tracklist symlink: %w", err)
			}
		}
	}

	if latestDateKey != "" {
		date, _ := time.ParseInLocation("2006-01-02", latestDateKey, cfg.Loc)
		dayData, dayCtx := buildDaylist(plays, date, cfg.Loc, cfg.Now, daylistLimit)
		pagePath := filepath.Join(daylistDir, latestDateKey, "index.html")
		title := fmt.Sprintf("Daylist — %s · %s", dayCtx.Label, formatDate(date, cfg.Loc))
		desc := fmt.Sprintf("A contextual mix for %s %s, blending that day's plays with tracks you favor at this weekday and time of day.", dayCtx.Weekday, strings.ToLower(dayCtx.Part))
		pl := makePlaylist("daylist", "daylist", title, dayCtx.Label, "Daylist · "+latestDateKey, desc, dayData, pagePath, "", cfg)
		summary := summarizePlaylist(pl, outDir, filepath.Join(daylistDir, "index.html"), filepath.Join(daylistDir, "tracks.txt"), dayData, cfg)
		result.Summaries = append(result.Summaries, summary)

		entries, _ := os.ReadDir(daylistDir)
		for _, e := range entries {
			if !e.IsDir() || len(e.Name()) != 10 {
				continue
			}
			key := e.Name()
			date, err := time.ParseInLocation("2006-01-02", key, cfg.Loc)
			if err != nil || !fileExists(filepath.Join(daylistDir, key, "index.html")) {
				continue
			}
			result.DaylistArchive = append(result.DaylistArchive, DaylistLink{
				Date:  key,
				Label: fmt.Sprintf("%s · %s", date.Format("Mon"), formatDate(date, cfg.Loc)),
				URL:   relURL(outDir, filepath.Join(daylistDir, key, "index.html")),
			})
		}
		sort.SliceStable(result.DaylistArchive, func(i, j int) bool {
			return result.DaylistArchive[i].Date > result.DaylistArchive[j].Date
		})
	}

	// Genre mixes: one stable page per genre, regenerated each run.
	genreMixes := buildGenreMixes(plays, cfg.Genres, cfg.Loc, genreMixLimit, genreMixTrackLimit)
	for _, gm := range genreMixes {
		pagePath := filepath.Join(playDir, "genre", gm.Slug, "index.html")
		title := gm.Name + " Mix"
		summary, err := writeAndSummarize("genre", gm.Slug, title, gm.Name, "Genre Mix", gm.Description, gm.Tracks, pagePath)
		if err != nil {
			return result, err
		}
		result.GenrePlaylists = append(result.GenrePlaylists, summary)
	}
	return result, nil
}
