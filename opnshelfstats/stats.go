package main

import (
	"bytes"
	"fmt"
	"html/template"
	"image"
	_ "image/gif"
	_ "image/jpeg"
	_ "image/png"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// -----------------------------------------------------------------------------
// Page model and aggregation
// -----------------------------------------------------------------------------

type pageOptions struct {
	Top        int
	ArtistTop  int
	Recent     int
	FullLog    bool
	Loc        *time.Location
	Title      string
	Now        time.Time
	TZLabel    string
	ArtEnabled bool
}

type pageTheme struct {
	Name    string
	Accent  string
	Accent2 string
	Soft    string
	Line    string
}

type chartBar struct {
	Label     string
	Value     int
	Height    float64
	ShowLabel bool
	Title     string
}

type ratingBar struct {
	Rating int
	Count  int
	Width  float64
}

type genreBar struct {
	Name  string
	Count int
	Width float64
}

type dayStat struct {
	Date     time.Time
	Movies   int
	Episodes int
	Total    int
	Minutes  float64
	Level    int
	Title    string
}

type heatCell struct {
	Empty bool
	Level int
	Title string
}

type heatYear struct {
	Year    int
	Cells   []heatCell
	Weeks   int
	Watches int
	Active  int
	Default bool
}

type showCard struct {
	ShowID     string
	Name       string
	Poster     string
	URL        string
	Initial    string
	Episodes   int
	Seasons    int
	Hours      string
	Genres     string
	Vote       float64
	Last       time.Time
	posterFile string
}

type movieCard struct {
	MovieID    string
	Title      string
	Poster     string
	URL        string
	Initial    string
	Year       string
	Runtime    string
	Watches    int
	Rating     int
	Genres     string
	Last       time.Time
	posterFile string
}

type artistCard struct {
	ID          string
	Name        string
	ProfilePath string
	Photo       string
	Initial     string
	URL         string
	Rank        int
	Works       int
	Movies      int
	Shows       int
	Watches     int
}

type ratedCard struct {
	Title    string
	Subtitle string
	Poster   string
	URL      string
	Initial  string
	Kind     string
	Rating   int
	When     time.Time
}

type watchItem struct {
	Kind     string
	Badge    string
	Title    string
	Subtitle string
	Poster   string
	URL      string
	Initial  string
	When     time.Time
	Rating   int
}

type followView struct {
	DID     string
	Handle  string
	Created time.Time
}

type listItemView struct {
	MediaID  string
	Kind     string
	Title    string
	Subtitle string
	Poster   string
	URL      string
	Initial  string
	Created  time.Time
}

type listView struct {
	Name        string
	Slug        string
	Description string
	IsDefault   bool
	Created     time.Time
	Items       []listItemView
	More        int
}

type PageData struct {
	AppName    string
	AppVersion string
	Title      string

	Handle      string
	DID         string
	PDS         string
	DisplayName string
	Initial     string
	AvatarURL   string

	GeneratedAt time.Time
	Now         time.Time
	Loc         *time.Location
	TZLabel     string
	Empty       bool
	Theme       pageTheme

	SyncedAt    time.Time
	Collections map[string]int
	RecordCount int
	Skipped     int
	Estimated   int
	ArtEnabled  bool

	MovieRecords   int
	UniqueMovies   int
	EpisodeRecords int
	UniqueShows    int
	UniqueSeasons  int
	ReWatches      int
	MovieMinutes   float64
	EpisodeMinutes float64
	TotalMinutes   float64
	RatingCount    int
	AvgRating      float64
	FirstWatch     time.Time
	LastWatch      time.Time
	DaysWatched    int
	ListCount      int
	FollowCount    int

	Months     []chartBar
	Years      []chartBar
	Weekdays   []chartBar
	Hours      []chartBar
	Ratings    []ratingBar
	Genres     []genreBar
	GenreChart []chartBar
	Days       []dayStat
	HeatYears  []heatYear

	TopShows   []showCard
	TopMovies  []movieCard
	TopArtists []artistCard
	TopRated   []ratedCard
	Recent     []watchItem
	Log        []watchItem

	Lists   []listView
	Follows []followView
}

func buildPage(cache dataCache, opts pageOptions) PageData {
	loc := opts.Loc
	if loc == nil {
		loc = time.Local
	}
	now := opts.Now
	if now.IsZero() {
		now = time.Now()
	}
	prefix := strings.TrimSpace(cache.Meta.ArtPrefix)
	if prefix == "" {
		prefix = "artwork/"
	}
	if !strings.HasSuffix(prefix, "/") {
		prefix += "/"
	}

	page := PageData{
		AppName:     appName,
		AppVersion:  appVersion,
		Handle:      cache.Meta.Handle,
		DID:         cache.Meta.DID,
		PDS:         strings.TrimRight(cache.Meta.PDS, "/"),
		DisplayName: cache.Profile.DisplayName,
		AvatarURL:   artURL(prefix, cache.Profile.AvatarFile),
		GeneratedAt: opts.Now,
		Now:         now,
		Loc:         loc,
		TZLabel:     opts.TZLabel,
		Theme:       gruvboxTheme("Gruvbox yellow", "#fabd2f", "#83a598"),
		SyncedAt:    cache.Meta.SyncedAt,
		Collections: cache.Meta.Collections,
		Skipped:     cache.Meta.Skipped,
		Estimated:   cache.Meta.Estimated,
		ArtEnabled:  opts.ArtEnabled,
	}
	if page.GeneratedAt.IsZero() {
		page.GeneratedAt = now
	}
	for _, count := range cache.Meta.Collections {
		page.RecordCount += count
	}
	if page.DisplayName == "" {
		page.DisplayName = page.Handle
	}
	if page.DisplayName == "" {
		page.DisplayName = "Opnshelf"
	}
	page.Initial = initialOf(page.DisplayName)
	if strings.TrimSpace(opts.Title) != "" {
		page.Title = opts.Title
	} else {
		page.Title = page.DisplayName + " · Opnshelf stats"
	}

	page.MovieRecords = len(cache.Movies)
	page.EpisodeRecords = len(cache.Episodes)
	page.RatingCount = len(cache.Ratings)
	page.ListCount = len(cache.Lists)
	page.FollowCount = len(cache.Follows)

	for _, f := range cache.Follows {
		page.Follows = append(page.Follows, followView{
			DID:     f.SubjectDID,
			Handle:  f.Handle,
			Created: f.Created,
		})
	}

	itemsByList := map[string][]listItemRecord{}
	for _, item := range cache.ListItems {
		itemsByList[item.ListRKey] = append(itemsByList[item.ListRKey], item)
	}
	for _, list := range cache.Lists {
		rkey := list.RKey
		if rkey == "" {
			rkey = uriRKey(list.URI)
		}
		items := itemsByList[rkey]
		sort.SliceStable(items, func(i, j int) bool { return items[i].Created.After(items[j].Created) })
		view := listView{
			Name:        list.Name,
			Slug:        list.Slug,
			Description: personaliseListDescription(list.Description),
			IsDefault:   list.IsDefault,
			Created:     list.Created,
		}
		const listItemLimit = 24
		for i, item := range items {
			if i >= listItemLimit {
				view.More = len(items) - listItemLimit
				break
			}
			view.Items = append(view.Items, listItemViewFor(cache, prefix, item))
		}
		page.Lists = append(page.Lists, view)
	}

	// Ratings are collapsed to the newest rating per media item so the page can
	// look a rating up directly while rendering movies, shows, and episodes.
	ratingByKey := map[string]ratingRecord{}
	for _, r := range cache.Ratings {
		key := ratingLookupKey(r.Kind, r.MediaID, r.Season, r.Episode)
		if old, ok := ratingByKey[key]; !ok || old.Created.Before(r.Created) {
			ratingByKey[key] = r
		}
	}

	movieCounts := map[string]int{}
	movieLast := map[string]time.Time{}
	movieSeen := map[string]struct{}{}
	for _, w := range cache.Movies {
		movieCounts[w.MovieID]++
		if w.Watched.After(movieLast[w.MovieID]) {
			movieLast[w.MovieID] = w.Watched
		}
		movieSeen[w.MovieID] = struct{}{}
	}

	type showAgg struct {
		id       string
		episodes int
		seasons  map[int]struct{}
		last     time.Time
		minutes  float64
	}
	shows := map[string]*showAgg{}
	episodeSeen := map[string]struct{}{}
	seasonSeen := map[string]struct{}{}
	reWatchEpisodes := 0
	days := map[string]struct{}{}
	daily := map[string]*dayStat{}
	var firstWatch, lastWatch time.Time

	for _, w := range cache.Movies {
		days[localDateKey(w.Watched, loc)] = struct{}{}
		if firstWatch.IsZero() || w.Watched.Before(firstWatch) {
			firstWatch = w.Watched
		}
		if w.Watched.After(lastWatch) {
			lastWatch = w.Watched
		}
		minutes := 0.0
		if meta := cache.MovieMeta[w.MovieID]; meta != nil {
			minutes = meta.Runtime
		}
		page.MovieMinutes += minutes
		day := dayFor(daily, w.Watched, loc)
		day.Movies++
		day.Minutes += minutes
	}

	for _, e := range cache.Episodes {
		days[localDateKey(e.Watched, loc)] = struct{}{}
		if firstWatch.IsZero() || e.Watched.Before(firstWatch) {
			firstWatch = e.Watched
		}
		if e.Watched.After(lastWatch) {
			lastWatch = e.Watched
		}
		key := episodeKey(e.ShowID, e.Season, e.Episode)
		if _, ok := episodeSeen[key]; ok {
			reWatchEpisodes++
		}
		episodeSeen[key] = struct{}{}
		seasonSeen[seasonKey(e.ShowID, e.Season)] = struct{}{}

		agg := shows[e.ShowID]
		if agg == nil {
			agg = &showAgg{id: e.ShowID, seasons: map[int]struct{}{}}
			shows[e.ShowID] = agg
		}
		agg.episodes++
		agg.seasons[e.Season] = struct{}{}
		if e.Watched.After(agg.last) {
			agg.last = e.Watched
		}
		minutes := 0.0
		if meta := cache.EpisodeMeta[key]; meta != nil {
			minutes = meta.Runtime
		}
		if minutes <= 0 {
			if meta := cache.ShowMeta[e.ShowID]; meta != nil {
				minutes = meta.EpisodeRuntime
			}
		}
		agg.minutes += minutes
		page.EpisodeMinutes += minutes
		day := dayFor(daily, e.Watched, loc)
		day.Episodes++
		day.Minutes += minutes
	}

	page.UniqueMovies = len(movieSeen)
	page.UniqueShows = len(shows)
	page.UniqueSeasons = len(seasonSeen)
	page.ReWatches = (page.MovieRecords - page.UniqueMovies) + reWatchEpisodes
	page.TotalMinutes = page.MovieMinutes + page.EpisodeMinutes
	page.DaysWatched = len(days)
	page.FirstWatch = firstWatch
	page.LastWatch = lastWatch
	page.Empty = page.MovieRecords == 0 && page.EpisodeRecords == 0 && page.RatingCount == 0

	if page.RatingCount > 0 {
		total := 0
		for _, r := range cache.Ratings {
			total += r.Rating
		}
		page.AvgRating = float64(total) / float64(page.RatingCount)
	}

	// Activity charts ---------------------------------------------------------
	monthCounts := map[string]int{}
	yearCounts := map[string]int{}
	weekdayCounts := map[int]int{}
	hourCounts := map[int]int{}
	for _, w := range cache.Movies {
		addActivity(w.Watched, loc, monthCounts, yearCounts, weekdayCounts, hourCounts)
	}
	for _, e := range cache.Episodes {
		addActivity(e.Watched, loc, monthCounts, yearCounts, weekdayCounts, hourCounts)
	}

	nowLocal := now.In(loc)
	monthStart := time.Date(nowLocal.Year(), nowLocal.Month(), 1, 0, 0, 0, 0, loc).AddDate(0, -23, 0)
	monthMax := 0
	for i := 0; i < 24; i++ {
		key := monthStart.AddDate(0, i, 0).Format("2006-01")
		if monthCounts[key] > monthMax {
			monthMax = monthCounts[key]
		}
	}
	for i := 0; i < 24; i++ {
		when := monthStart.AddDate(0, i, 0)
		key := when.Format("2006-01")
		count := monthCounts[key]
		page.Months = append(page.Months, chartBar{
			Label:     when.Format("Jan"),
			Value:     count,
			Height:    barHeight(count, monthMax),
			ShowLabel: i%3 == 0 || i == 23,
			Title:     when.Format("January 2006") + fmt.Sprintf(" · %d watches", count),
		})
	}

	if len(yearCounts) > 0 {
		firstYear, lastYear := 0, 0
		for key := range yearCounts {
			y, _ := strconv.Atoi(key)
			if firstYear == 0 || y < firstYear {
				firstYear = y
			}
			if y > lastYear {
				lastYear = y
			}
		}
		yearMax := 0
		for _, count := range yearCounts {
			if count > yearMax {
				yearMax = count
			}
		}
		for y := firstYear; y <= lastYear; y++ {
			key := strconv.Itoa(y)
			count := yearCounts[key]
			page.Years = append(page.Years, chartBar{
				Label:     key,
				Value:     count,
				Height:    barHeight(count, yearMax),
				ShowLabel: true,
				Title:     key + fmt.Sprintf(" · %d watches", count),
			})
		}
	}

	weekdayOrder := []time.Weekday{time.Monday, time.Tuesday, time.Wednesday, time.Thursday, time.Friday, time.Saturday, time.Sunday}
	weekdayMax := 0
	for _, count := range weekdayCounts {
		if count > weekdayMax {
			weekdayMax = count
		}
	}
	for _, day := range weekdayOrder {
		count := weekdayCounts[int(day)]
		page.Weekdays = append(page.Weekdays, chartBar{
			Label:     day.String()[:3],
			Value:     count,
			Height:    barHeight(count, weekdayMax),
			ShowLabel: true,
			Title:     day.String() + fmt.Sprintf(" · %d watches", count),
		})
	}

	hourMax := 0
	for _, count := range hourCounts {
		if count > hourMax {
			hourMax = count
		}
	}
	for hour := 0; hour < 24; hour++ {
		count := hourCounts[hour]
		page.Hours = append(page.Hours, chartBar{
			Label:     fmt.Sprintf("%02d", hour),
			Value:     count,
			Height:    barHeight(count, hourMax),
			ShowLabel: hour%3 == 0,
			Title:     fmt.Sprintf("%02d:00 · %d watches", hour, count),
		})
	}

	// Daily activity ----------------------------------------------------------
	if !firstWatch.IsZero() && !lastWatch.IsZero() {
		active := make([]*dayStat, 0, len(daily))
		for _, stat := range daily {
			active = append(active, stat)
		}
		sort.SliceStable(active, func(i, j int) bool { return active[i].Date.Before(active[j].Date) })

		percentiles := make([]int, 0, len(active))
		for _, stat := range active {
			stat.Total = stat.Movies + stat.Episodes
			percentiles = append(percentiles, stat.Total)
		}
		sort.Ints(percentiles)
		p50 := percentile(percentiles, 0.50)
		p75 := percentile(percentiles, 0.75)
		p90 := percentile(percentiles, 0.90)
		for _, stat := range active {
			stat.Level = dailyLevel(stat.Total, p50, p75, p90)
			noun := "watches"
			if stat.Total == 1 {
				noun = "watch"
			}
			stat.Title = fmt.Sprintf("%s · %d %s · %s",
				stat.Date.Format("Mon, Jan 2, 2006"), stat.Total, noun, fmtWatchDuration(stat.Minutes))
			page.Days = append(page.Days, *stat)
		}

		type yearAgg struct {
			watches int
			active  int
		}
		yearTotals := map[int]*yearAgg{}
		for _, stat := range daily {
			year := stat.Date.Year()
			agg := yearTotals[year]
			if agg == nil {
				agg = &yearAgg{}
				yearTotals[year] = agg
			}
			agg.watches += stat.Total
			agg.active++
		}

		firstYear := firstWatch.In(loc).Year()
		lastYear := lastWatch.In(loc).Year()
		defaultYear := nowLocal.Year()
		if _, ok := yearTotals[defaultYear]; !ok {
			defaultYear = lastYear
		}
		todayCivil := time.Date(nowLocal.Year(), nowLocal.Month(), nowLocal.Day(), 0, 0, 0, 0, time.UTC)

		// One heatmap per year, newest first, like GitHub's contribution years.
		// Civil dates are iterated in UTC to avoid DST drift.
		for year := lastYear; year >= firstYear; year-- {
			agg := yearTotals[year]
			if agg == nil {
				continue
			}
			startDate := time.Date(year, 1, 1, 0, 0, 0, 0, time.UTC)
			endDate := time.Date(year, 12, 31, 0, 0, 0, 0, time.UTC)
			cells := make([]heatCell, 0, 371)
			for i := 0; i < (int(startDate.Weekday())+6)%7; i++ {
				cells = append(cells, heatCell{Empty: true})
			}
			for d := startDate; !d.After(endDate); d = d.AddDate(0, 0, 1) {
				if year == nowLocal.Year() && d.After(todayCivil) {
					cells = append(cells, heatCell{Empty: true})
					continue
				}
				if stat := daily[d.Format("2006-01-02")]; stat != nil {
					cells = append(cells, heatCell{Level: stat.Level, Title: stat.Title})
				} else {
					cells = append(cells, heatCell{Title: d.Format("Mon, Jan 2, 2006") + " · no watches"})
				}
			}
			for len(cells)%7 != 0 {
				cells = append(cells, heatCell{Empty: true})
			}
			page.HeatYears = append(page.HeatYears, heatYear{
				Year:    year,
				Cells:   cells,
				Weeks:   len(cells) / 7,
				Watches: agg.watches,
				Active:  agg.active,
				Default: year == defaultYear,
			})
		}
	}

	// Ratings distribution ----------------------------------------------------
	ratingCounts := map[int]int{}
	for _, r := range cache.Ratings {
		ratingCounts[r.Rating]++
	}
	ratingMax := 0
	for _, count := range ratingCounts {
		if count > ratingMax {
			ratingMax = count
		}
	}
	for rating := 1; rating <= 10; rating++ {
		count := ratingCounts[rating]
		page.Ratings = append(page.Ratings, ratingBar{
			Rating: rating,
			Count:  count,
			Width:  barHeight(count, ratingMax),
		})
	}

	// Genre breakdown ---------------------------------------------------------
	genreCounts := map[string]int{}
	for _, w := range cache.Movies {
		if meta := cache.MovieMeta[w.MovieID]; meta != nil {
			for _, genre := range meta.Genres {
				genreCounts[genre]++
			}
		}
	}
	for _, e := range cache.Episodes {
		if meta := cache.ShowMeta[e.ShowID]; meta != nil {
			for _, genre := range meta.Genres {
				genreCounts[genre]++
			}
		}
	}
	genreNames := make([]string, 0, len(genreCounts))
	for name := range genreCounts {
		genreNames = append(genreNames, name)
	}
	sort.SliceStable(genreNames, func(i, j int) bool {
		if genreCounts[genreNames[i]] != genreCounts[genreNames[j]] {
			return genreCounts[genreNames[i]] > genreCounts[genreNames[j]]
		}
		return genreNames[i] < genreNames[j]
	})
	genreMax := 0
	if len(genreNames) > 0 {
		genreMax = genreCounts[genreNames[0]]
	}
	for i, name := range genreNames {
		if i >= 12 {
			break
		}
		count := genreCounts[name]
		page.Genres = append(page.Genres, genreBar{
			Name:  name,
			Count: count,
			Width: barHeight(count, genreMax),
		})
	}

	for i, name := range genreNames {
		if i >= 12 {
			break
		}
		count := genreCounts[name]
		label := name
		if len(label) > 7 {
			label = strings.TrimSpace(label[:6]) + "…"
		}
		page.GenreChart = append(page.GenreChart, chartBar{
			Label:     label,
			Value:     count,
			Height:    barHeight(count, genreMax),
			ShowLabel: true,
			Title:     fmt.Sprintf("%s · %d watches", name, count),
		})
	}

	// Top shows ---------------------------------------------------------------
	showList := make([]*showAgg, 0, len(shows))
	for _, agg := range shows {
		showList = append(showList, agg)
	}
	sort.SliceStable(showList, func(i, j int) bool {
		if showList[i].episodes != showList[j].episodes {
			return showList[i].episodes > showList[j].episodes
		}
		return showList[i].last.After(showList[j].last)
	})
	for i, agg := range showList {
		if i >= opts.Top {
			break
		}
		meta := cache.ShowMeta[agg.id]
		card := showCard{
			ShowID:   agg.id,
			Name:     "Show " + agg.id,
			URL:      tmdbShowURL(agg.id),
			Episodes: agg.episodes,
			Seasons:  len(agg.seasons),
			Hours:    fmtWatchDuration(agg.minutes),
			Last:     agg.last,
		}
		if meta != nil {
			if strings.TrimSpace(meta.Name) != "" {
				card.Name = meta.Name
			}
			card.Poster = artURL(prefix, meta.PosterFile)
			card.posterFile = meta.PosterFile
			card.Genres = strings.Join(meta.Genres, " · ")
			card.Vote = meta.VoteAverage
		}
		card.Initial = initialOf(card.Name)
		page.TopShows = append(page.TopShows, card)
	}

	// Top movies --------------------------------------------------------------
	movieIDs := make([]string, 0, len(movieCounts))
	for id := range movieCounts {
		movieIDs = append(movieIDs, id)
	}
	sort.SliceStable(movieIDs, func(i, j int) bool {
		wi, wj := movieCounts[movieIDs[i]], movieCounts[movieIDs[j]]
		if wi != wj {
			return wi > wj
		}
		ri := ratingByKey[ratingLookupKey("movie", movieIDs[i], 0, 0)].Rating
		rj := ratingByKey[ratingLookupKey("movie", movieIDs[j], 0, 0)].Rating
		if ri != rj {
			return ri > rj
		}
		return movieLast[movieIDs[i]].After(movieLast[movieIDs[j]])
	})
	for i, id := range movieIDs {
		if i >= opts.Top {
			break
		}
		meta := cache.MovieMeta[id]
		card := movieCard{
			MovieID: id,
			Title:   "Movie " + id,
			URL:     tmdbMovieURL(id),
			Watches: movieCounts[id],
			Last:    movieLast[id],
		}
		if meta != nil {
			if strings.TrimSpace(meta.Title) != "" {
				card.Title = meta.Title
			}
			card.Poster = artURL(prefix, meta.PosterFile)
			card.posterFile = meta.PosterFile
			card.Year = yearOf(meta.ReleaseDate)
			card.Runtime = fmtWatchDuration(meta.Runtime)
			card.Genres = strings.Join(meta.Genres, " · ")
		}
		if rating, ok := ratingByKey[ratingLookupKey("movie", id, 0, 0)]; ok {
			card.Rating = rating.Rating
		}
		card.Initial = initialOf(card.Title)
		page.TopMovies = append(page.TopMovies, card)
	}

	// Most watched artists -----------------------------------------------------
	type artistAgg struct {
		id          string
		name        string
		profilePath string
		works       map[string]struct{}
		movies      int
		shows       int
		watches     int
	}
	artists := map[string]*artistAgg{}
	addArtist := func(person personMeta, workKey, kind string, watches int) {
		if strings.TrimSpace(person.ID) == "" || strings.TrimSpace(person.Name) == "" {
			return
		}
		agg := artists[person.ID]
		if agg == nil {
			agg = &artistAgg{id: person.ID, name: person.Name, profilePath: person.ProfilePath, works: map[string]struct{}{}}
			artists[person.ID] = agg
		}
		if agg.profilePath == "" && person.ProfilePath != "" {
			agg.profilePath = person.ProfilePath
		}
		agg.works[workKey] = struct{}{}
		if kind == "movie" {
			agg.movies++
		} else {
			agg.shows++
		}
		agg.watches += watches
	}
	for id, count := range movieCounts {
		meta := cache.MovieMeta[id]
		if meta == nil {
			continue
		}
		for _, person := range meta.People {
			addArtist(person, "movie:"+id, "movie", count)
		}
	}
	for id, agg := range shows {
		meta := cache.ShowMeta[id]
		if meta == nil {
			continue
		}
		for _, person := range meta.People {
			addArtist(person, "show:"+id, "show", agg.episodes)
		}
	}
	artistList := make([]*artistAgg, 0, len(artists))
	for _, agg := range artists {
		artistList = append(artistList, agg)
	}
	sort.SliceStable(artistList, func(i, j int) bool {
		if len(artistList[i].works) != len(artistList[j].works) {
			return len(artistList[i].works) > len(artistList[j].works)
		}
		if artistList[i].watches != artistList[j].watches {
			return artistList[i].watches > artistList[j].watches
		}
		return strings.ToLower(artistList[i].name) < strings.ToLower(artistList[j].name)
	})
	artistLimit := opts.ArtistTop
	if artistLimit <= 0 {
		artistLimit = 10
	}
	for i, agg := range artistList {
		if i >= artistLimit {
			break
		}
		card := artistCard{
			ID:          agg.id,
			Name:        agg.name,
			ProfilePath: agg.profilePath,
			Rank:        i + 1,
			Works:       len(agg.works),
			Movies:      agg.movies,
			Shows:       agg.shows,
			Watches:     agg.watches,
		}
		card.URL = "https://www.themoviedb.org/person/" + urlPath(card.ID)
		card.Initial = initialOf(card.Name)
		page.TopArtists = append(page.TopArtists, card)
	}

	// Highest rated -----------------------------------------------------------
	dedupedRatings := make([]ratingRecord, 0, len(ratingByKey))
	for _, r := range ratingByKey {
		dedupedRatings = append(dedupedRatings, r)
	}
	sort.SliceStable(dedupedRatings, func(i, j int) bool {
		if dedupedRatings[i].Rating != dedupedRatings[j].Rating {
			return dedupedRatings[i].Rating > dedupedRatings[j].Rating
		}
		return dedupedRatings[i].Created.After(dedupedRatings[j].Created)
	})
	for i, r := range dedupedRatings {
		if i >= opts.Top {
			break
		}
		page.TopRated = append(page.TopRated, ratedCardFor(cache, prefix, r))
	}

	// Recent and full log -----------------------------------------------------
	var all []watchItem
	for _, w := range cache.Movies {
		meta := cache.MovieMeta[w.MovieID]
		item := watchItem{
			Kind:   "movie",
			Badge:  "MOVIE",
			Title:  "Movie " + w.MovieID,
			URL:    tmdbMovieURL(w.MovieID),
			When:   w.Watched,
			Poster: "",
		}
		if meta != nil {
			if strings.TrimSpace(meta.Title) != "" {
				item.Title = meta.Title
			}
			item.Poster = artURL(prefix, meta.PosterFile)
			item.Subtitle = strings.Join(nonEmpty(yearOf(meta.ReleaseDate), fmtWatchDuration(meta.Runtime)), " · ")
		}
		if rating, ok := ratingByKey[ratingLookupKey("movie", w.MovieID, 0, 0)]; ok {
			item.Rating = rating.Rating
		}
		item.Initial = initialOf(item.Title)
		all = append(all, item)
	}
	for _, e := range cache.Episodes {
		meta := cache.ShowMeta[e.ShowID]
		epMeta := cache.EpisodeMeta[episodeKey(e.ShowID, e.Season, e.Episode)]
		item := watchItem{
			Kind:  "episode",
			Badge: fmt.Sprintf("S%02dE%02d", e.Season, e.Episode),
			Title: "Show " + e.ShowID,
			URL:   tmdbShowURL(e.ShowID),
			When:  e.Watched,
		}
		if meta != nil {
			if strings.TrimSpace(meta.Name) != "" {
				item.Title = meta.Name
			}
			item.Poster = artURL(prefix, meta.PosterFile)
		}
		if epMeta != nil && strings.TrimSpace(epMeta.Name) != "" {
			item.Subtitle = epMeta.Name
		}
		if rating, ok := ratingByKey[ratingLookupKey("episode", e.ShowID, e.Season, e.Episode)]; ok {
			item.Rating = rating.Rating
		} else if rating, ok := ratingByKey[ratingLookupKey("show", e.ShowID, 0, 0)]; ok {
			item.Rating = rating.Rating
		}
		item.Initial = initialOf(item.Title)
		all = append(all, item)
	}
	sort.SliceStable(all, func(i, j int) bool { return all[i].When.After(all[j].When) })
	if opts.Recent > 0 && len(all) > opts.Recent {
		page.Recent = append([]watchItem(nil), all[:opts.Recent]...)
	} else {
		page.Recent = all
	}
	if opts.FullLog {
		page.Log = all
	}

	return page
}

func addActivity(when time.Time, loc *time.Location, months map[string]int, years map[string]int, weekdays map[int]int, hours map[int]int) {
	local := when.In(loc)
	months[local.Format("2006-01")]++
	years[local.Format("2006")]++
	weekdays[int(local.Weekday())]++
	hours[local.Hour()]++
}

func localDateKey(when time.Time, loc *time.Location) string {
	return when.In(loc).Format("2006-01-02")
}

func dayFor(daily map[string]*dayStat, when time.Time, loc *time.Location) *dayStat {
	key := localDateKey(when, loc)
	stat := daily[key]
	if stat == nil {
		local := when.In(loc)
		stat = &dayStat{Date: time.Date(local.Year(), local.Month(), local.Day(), 0, 0, 0, 0, loc)}
		daily[key] = stat
	}
	return stat
}

func percentile(sorted []int, p float64) int {
	if len(sorted) == 0 {
		return 0
	}
	index := int(math.Ceil(p*float64(len(sorted)))) - 1
	if index < 0 {
		index = 0
	}
	if index >= len(sorted) {
		index = len(sorted) - 1
	}
	return sorted[index]
}

func dailyLevel(count, p50, p75, p90 int) int {
	switch {
	case count <= 0:
		return 0
	case count <= p50:
		return 1
	case count <= p75:
		return 2
	case count <= p90:
		return 3
	default:
		return 4
	}
}

func barHeight(value, max int) float64 {
	if value <= 0 || max <= 0 {
		return 0
	}
	height := float64(value) / float64(max) * 100
	if height < 2 {
		height = 2
	}
	if height > 100 {
		height = 100
	}
	return math.Round(height*10) / 10
}

func ratingLookupKey(kind, mediaID string, season, episode int) string {
	if kind == "episode" || kind == "season" {
		return fmt.Sprintf("%s|%s|%d|%d", kind, mediaID, season, episode)
	}
	return kind + "|" + mediaID
}

func ratedCardFor(cache dataCache, prefix string, r ratingRecord) ratedCard {
	card := ratedCard{
		Kind:   titleCase(r.Kind),
		Rating: r.Rating,
		When:   r.Created,
		URL:    tmdbShowURL(r.MediaID),
	}
	var posterFile string
	switch r.Kind {
	case "movie":
		card.URL = tmdbMovieURL(r.MediaID)
		card.Title = "Movie " + r.MediaID
		if meta := cache.MovieMeta[r.MediaID]; meta != nil {
			if meta.Title != "" {
				card.Title = meta.Title
			}
			posterFile = meta.PosterFile
			card.Subtitle = strings.Join(nonEmpty(yearOf(meta.ReleaseDate), fmtWatchDuration(meta.Runtime)), " · ")
		}
	case "show":
		card.Title = "Show " + r.MediaID
		card.Subtitle = "Series"
		if meta := cache.ShowMeta[r.MediaID]; meta != nil {
			if meta.Name != "" {
				card.Title = meta.Name
			}
			posterFile = meta.PosterFile
			card.Subtitle = strings.Join(nonEmpty(yearOf(meta.FirstAirDate), firstGenre(meta.Genres)), " · ")
		}
	case "season":
		card.Title = "Show " + r.MediaID
		card.Kind = fmt.Sprintf("Season %d", r.Season)
		card.URL = tmdbShowURL(r.MediaID)
		if meta := cache.ShowMeta[r.MediaID]; meta != nil {
			if meta.Name != "" {
				card.Title = meta.Name
			}
			posterFile = meta.PosterFile
			card.Subtitle = strings.Join(nonEmpty(yearOf(meta.FirstAirDate), firstGenre(meta.Genres)), " · ")
		}
	case "episode":
		card.Title = "Show " + r.MediaID
		card.Subtitle = fmt.Sprintf("S%02dE%02d", r.Season, r.Episode)
		if ep := cache.EpisodeMeta[episodeKey(r.MediaID, r.Season, r.Episode)]; ep != nil && ep.Name != "" {
			card.Subtitle += " · " + ep.Name
		}
		if meta := cache.ShowMeta[r.MediaID]; meta != nil {
			if meta.Name != "" {
				card.Title = meta.Name
			}
			posterFile = meta.PosterFile
		}
	}
	card.Poster = artURL(prefix, posterFile)
	card.Initial = initialOf(card.Title)
	return card
}

func listItemViewFor(cache dataCache, prefix string, item listItemRecord) listItemView {
	view := listItemView{
		MediaID: item.MediaID,
		Kind:    titleCase(item.Kind),
		Created: item.Created,
		URL:     tmdbShowURL(item.MediaID),
	}
	var posterFile string
	switch item.Kind {
	case "movie":
		view.URL = tmdbMovieURL(item.MediaID)
		view.Title = "Movie " + item.MediaID
		if meta := cache.MovieMeta[item.MediaID]; meta != nil {
			if meta.Title != "" {
				view.Title = meta.Title
			}
			posterFile = meta.PosterFile
			view.Subtitle = strings.Join(nonEmpty(yearOf(meta.ReleaseDate), fmtWatchDuration(meta.Runtime)), " · ")
		}
	case "show":
		view.Title = "Show " + item.MediaID
		if meta := cache.ShowMeta[item.MediaID]; meta != nil {
			if meta.Name != "" {
				view.Title = meta.Name
			}
			posterFile = meta.PosterFile
			view.Subtitle = strings.Join(nonEmpty(yearOf(meta.FirstAirDate), firstGenre(meta.Genres)), " · ")
		}
	case "season":
		view.Title = "Show " + item.MediaID
		view.Kind = fmt.Sprintf("Season %d", item.Season)
		if meta := cache.ShowMeta[item.MediaID]; meta != nil {
			if meta.Name != "" {
				view.Title = meta.Name
			}
			posterFile = meta.PosterFile
			view.Subtitle = strings.Join(nonEmpty(yearOf(meta.FirstAirDate), firstGenre(meta.Genres)), " · ")
		}
	case "episode":
		view.Title = "Show " + item.MediaID
		view.Kind = fmt.Sprintf("S%02dE%02d", item.Season, item.Episode)
		if ep := cache.EpisodeMeta[episodeKey(item.MediaID, item.Season, item.Episode)]; ep != nil && ep.Name != "" {
			view.Subtitle = ep.Name
		}
		if meta := cache.ShowMeta[item.MediaID]; meta != nil {
			if meta.Name != "" {
				view.Title = meta.Name
			}
			posterFile = meta.PosterFile
		}
	}
	view.Poster = artURL(prefix, posterFile)
	view.Initial = initialOf(view.Title)
	return view
}

func artURL(prefix, file string) string {
	file = strings.TrimSpace(file)
	if file == "" {
		return ""
	}
	if strings.HasPrefix(file, "http://") || strings.HasPrefix(file, "https://") || strings.HasPrefix(file, "/") {
		return file
	}
	return prefix + file
}

func initialOf(s string) string {
	for _, r := range strings.TrimSpace(s) {
		return strings.ToUpper(string(r))
	}
	return "?"
}

func yearOf(date string) string {
	date = strings.TrimSpace(date)
	if len(date) >= 4 {
		return date[:4]
	}
	return ""
}

func firstGenre(genres []string) string {
	if len(genres) == 0 {
		return ""
	}
	return genres[0]
}

// personaliseListDescription rewrites OpenShelf's default second-person list
// copy into the first person used by the rest of the page.
func personaliseListDescription(description string) string {
	switch strings.TrimSpace(description) {
	case "Items you want to watch":
		return "Items I want to watch"
	case "Your favorite items":
		return "My favorite items"
	default:
		return description
	}
}

func nonEmpty(values ...string) []string {
	out := make([]string, 0, len(values))
	for _, value := range values {
		if strings.TrimSpace(value) != "" {
			out = append(out, value)
		}
	}
	return out
}

func titleCase(s string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		return ""
	}
	return strings.ToUpper(s[:1]) + s[1:]
}

func tmdbMovieURL(id string) string {
	return "https://www.themoviedb.org/movie/" + urlPath(id)
}

func tmdbShowURL(id string) string {
	return "https://www.themoviedb.org/tv/" + urlPath(id)
}

// -----------------------------------------------------------------------------
// Artwork-derived theme
// -----------------------------------------------------------------------------

func gruvboxTheme(name, accent, accent2 string) pageTheme {
	return pageTheme{
		Name:    name,
		Accent:  accent,
		Accent2: accent2,
		Soft:    accent + "24",
		Line:    accent + "66",
	}
}

func applyTheme(page *PageData, artDir string) {
	var candidates []string
	for _, show := range page.TopShows {
		if show.posterFile != "" {
			candidates = append(candidates, show.posterFile)
		}
	}
	for _, movie := range page.TopMovies {
		if movie.posterFile != "" {
			candidates = append(candidates, movie.posterFile)
		}
	}
	for _, file := range candidates {
		hue, ok := dominantHue(filepath.Join(artDir, file))
		if !ok {
			continue
		}
		type accent struct {
			name    string
			hue     int
			color   string
			partner string
		}
		accents := []accent{
			{"Gruvbox red", 6, "#fb4934", "#fabd2f"},
			{"Gruvbox orange", 27, "#fe8019", "#fabd2f"},
			{"Gruvbox yellow", 44, "#fabd2f", "#83a598"},
			{"Gruvbox green", 61, "#b8bb26", "#83a598"},
			{"Gruvbox aqua", 89, "#8ec07c", "#fabd2f"},
			{"Gruvbox blue", 122, "#83a598", "#fabd2f"},
			{"Gruvbox purple", 345, "#d3869b", "#b8bb26"},
		}
		best := accents[0]
		bestDistance := 360
		for _, candidate := range accents {
			distance := hue - candidate.hue
			if distance < 0 {
				distance = -distance
			}
			if distance > 180 {
				distance = 360 - distance
			}
			if distance < bestDistance {
				best, bestDistance = candidate, distance
			}
		}
		page.Theme = gruvboxTheme(best.name, best.color, best.partner)
		return
	}
}

func dominantHue(path string) (int, bool) {
	file, err := os.Open(path)
	if err != nil {
		return 0, false
	}
	defer file.Close()

	img, _, err := image.Decode(file)
	if err != nil {
		return 0, false
	}
	bounds := img.Bounds()
	width := bounds.Dx()
	height := bounds.Dy()
	if width == 0 || height == 0 {
		return 0, false
	}
	step := 1
	if width > 96 {
		step = width / 96
	}
	if step < 1 {
		step = 1
	}

	weights := make([]float64, 24)
	for y := bounds.Min.Y; y < bounds.Max.Y; y += step {
		for x := bounds.Min.X; x < bounds.Max.X; x += step {
			r, g, b, _ := img.At(x, y).RGBA()
			hue, saturation, value := rgbToHSV(float64(r)/65535, float64(g)/65535, float64(b)/65535)
			if saturation < 0.24 || value < 0.18 || value > 0.96 {
				continue
			}
			bin := int(hue/15) % 24
			weights[bin] += saturation * (0.4 + value)
		}
	}

	best, bestWeight := -1, 0.0
	total := 0.0
	for bin, weight := range weights {
		total += weight
		if weight > bestWeight {
			best, bestWeight = bin, weight
		}
	}
	if best < 0 || total < 1 {
		return 0, false
	}
	return best*15 + 7, true
}

func rgbToHSV(r, g, b float64) (hue, saturation, value float64) {
	max := math.Max(r, math.Max(g, b))
	min := math.Min(r, math.Min(g, b))
	delta := max - min
	value = max
	if max > 0 {
		saturation = delta / max
	}
	if delta == 0 {
		return 0, saturation, value
	}
	switch max {
	case r:
		hue = math.Mod((g-b)/delta, 6)
	case g:
		hue = (b-r)/delta + 2
	default:
		hue = (r-g)/delta + 4
	}
	hue *= 60
	if hue < 0 {
		hue += 360
	}
	return hue, saturation, value
}

// -----------------------------------------------------------------------------
// Rendering
// -----------------------------------------------------------------------------

func writePage(path string, page PageData) error {
	funcs := template.FuncMap{
		"num":       comma,
		"dur":       fmtWatchDuration,
		"date":      func(t time.Time) string { return formatDate(t, page.Loc) },
		"month":     func(t time.Time) string { return formatMonth(t, page.Loc) },
		"datetime":  func(t time.Time) string { return formatDateTime(t, page.Loc) },
		"timeofday": func(t time.Time) string { return formatTimeOfDay(t, page.Loc) },
		"w": func(p float64) template.CSS {
			return template.CSS(fmt.Sprintf("width:%.2f%%", clamp(p, 0, 100)))
		},
		"h": func(p float64) template.CSS {
			return template.CSS(fmt.Sprintf("height:%.2f%%", clamp(p, 0, 100)))
		},
		"add":  func(a, b int) int { return a + b },
		"sub":  func(a, b int) int { return a - b },
		"pad2": func(n int) string { return fmt.Sprintf("%02d", n) },
		"hours": func(minutes float64) string {
			return fmt.Sprintf("%s h", comma(int(math.Round(minutes/60))))
		},
	}

	tpl, err := template.New("page").Funcs(funcs).ParseFS(templateFS, "template.html")
	if err != nil {
		return fmt.Errorf("parse template: %w", err)
	}
	var buf bytes.Buffer
	if err := tpl.ExecuteTemplate(&buf, "template.html", page); err != nil {
		return fmt.Errorf("render template: %w", err)
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	return writeFileAtomic(path, buf.Bytes(), 0o644)
}

func fmtWatchDuration(minutes float64) string {
	if minutes <= 0 {
		return ""
	}
	total := int(math.Round(minutes))
	hours := total / 60
	mins := total % 60
	if hours == 0 {
		return fmt.Sprintf("%dm", mins)
	}
	if mins == 0 {
		return fmt.Sprintf("%dh", hours)
	}
	return fmt.Sprintf("%dh %dm", hours, mins)
}

func comma(n int) string {
	sign := ""
	if n < 0 {
		sign = "-"
		n = -n
	}
	s := strconv.Itoa(n)
	if len(s) <= 3 {
		return sign + s
	}
	var parts []string
	for len(s) > 3 {
		parts = append([]string{s[len(s)-3:]}, parts...)
		s = s[:len(s)-3]
	}
	parts = append([]string{s}, parts...)
	return sign + strings.Join(parts, ",")
}

func clamp(value, low, high float64) float64 {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

func formatDate(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2, 2006")
}

func formatMonth(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("January 2006")
}

func formatDateTime(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2, 2006 · 15:04")
}

func formatTimeOfDay(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("15:04")
}
