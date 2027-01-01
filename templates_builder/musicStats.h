#ifndef MUSICSTATS_H
#define MUSICSTATS_H

#include "moviesStats.h"

#define MUSICSTATS_APP_NAME "musicStats"
#define MUSICSTATS_APP_VERSION "0.5.0"
#define MUSICSTATS_DEFAULT_REPO "did:plc:3bccblko4lpuzhhpootcbhqm"
#define MUSICSTATS_DEFAULT_COLLECTION "fm.teal.feed.play"
#define MUSICSTATS_DEFAULT_STATUS_COLL "fm.teal.actor.status"
#define MUSICSTATS_DEFAULT_STATUS_RKEY "self"
#define MUSICSTATS_TOOLKIT_USE_COLL "click.croft.toolkit.use"
#define MUSICSTATS_DATA_CACHE_SCHEMA "musicStats.cache"
#define MUSICSTATS_LEGACY_DATA_CACHE_SCHEMA "tealstats.cache"
#define MUSICSTATS_DATA_CACHE_VERSION 5
#define MUSICSTATS_DEFAULT_WORKERS 8
#define MUSICSTATS_RECORDS_PER_PAGE 100

VEC_DECL(PlayVec, struct Play);
VEC_DECL(ArtistStatVec, struct ArtistStat);
VEC_DECL(AlbumStatVec, struct AlbumStat);
VEC_DECL(TrackStatVec, struct TrackStat);
VEC_DECL(RepeatStatVec, struct RepeatStat);
VEC_DECL(BucketVec, struct Bucket);
VEC_DECL(MusicStatsDayStatVec, struct MusicStatsDayStat);
VEC_DECL(MusicStatsHeatCellVec, struct MusicStatsHeatCell);
VEC_DECL(MusicStatsHeatYearVec, struct MusicStatsHeatYear);
VEC_DECL(MonthStatVec, struct MonthStat);
VEC_DECL(ClientStatVec, struct ClientStat);
VEC_DECL(KPIVec, struct KPI);
VEC_DECL(HighlightVec, struct Highlight);
VEC_DECL(PlayRowVec, struct PlayRow);
VEC_DECL(OnThisDayYearVec, struct OnThisDayYear);
VEC_DECL(LyricLineVec, struct LyricLine);
VEC_DECL(LyricSongVec, struct LyricSong);
VEC_DECL(PlaylistSummaryVec, struct PlaylistSummary);
VEC_DECL(DaylistLinkVec, struct DaylistLink);
VEC_DECL(PlaylistTrackVec, struct PlaylistTrack);
VEC_DECL(PlaylistTrackDataVec, struct PlaylistTrackData);
VEC_DECL(YtMetaVec, struct YtMetaEntry);
VEC_DECL(GenrePairVec, struct GenrePair);
VEC_DECL(FixVec, struct DurationFix);
VEC_DECL(YearReviewStatVec, struct YearReviewStat);
VEC_DECL(YearReviewMonthVec, struct YearReviewMonth);
VEC_DECL(YearReviewLinkVec, struct YearReviewLink);

typedef struct Play {
    char *URI;
    char *Track;
    StrVec ArtistNames;
    char *ArtistCredit;
    char *Album;
    char *Release;
    double Duration;
    Time Played;
    char *Client;
    char *TrackKey;
    char *AlbumKey;
    char *TrackID;
    char *AlbumID;
    char *Source;
    char *SourceURL;
    char *ArtistLastFM;
    char *AlbumLastFM;
    char *TrackLastFM;
    bool ArtistLastFMChecked;
    bool AlbumLastFMChecked;
    bool TrackLastFMChecked;
    char *ArtworkFile;
    char *ArtworkSource;
    char *ArtworkSourceURL;
} Play;

typedef struct ArtistRecord {
    char *ID;
    char *Name;
    char *LastFM;
    bool LastFMChecked;
} ArtistRecord;

typedef struct AlbumRecord {
    char *ID;
    char *Key;
    char *Name;
    char *ArtistCredit;
    char *ArtistName;
    char *Release;
    char *LastFM;
    bool LastFMChecked;
    char *ArtworkFile;
    char *ArtworkSource;
    char *ArtworkSourceURL;
} AlbumRecord;

typedef struct TrackRecord {
    char *ID;
    char *Key;
    char *Name;
    char *ArtistCredit;
    char *ArtistName;
    char *Release;
    char *AlbumID;
    StrVec ArtistIDs;
    char *LastFM;
    bool LastFMChecked;
    char *Source;
    char *SourceURL;
} TrackRecord;

typedef struct LyricsRecord {
    char *TrackKey;
    char *Track;
    char *Artist;
    char *Album;
    StrVec Lines;
    char *Source;
    char *SourceID;
    bool Missing;
    Time CheckedAt;
} LyricsRecord;

typedef struct GenreRecord {
    char *Name;
    StrVec Genres;
    char *Source;
    char *SourceID;
    bool Missing;
    Time CheckedAt;
} GenreRecord;

typedef struct GenreCache {
    StringMap Artists;
    StringMap Albums;
    StringMap Tracks;
} GenreCache;

typedef struct YtMeta {
    char *URL;
    char *Thumb;
    double Duration;
    char *ID;
    bool Missing;
    char *Error;
    Time CheckedAt;
} YtMeta;

typedef struct YtMetaEntry {
    char *Key;
    YtMeta Meta;
} YtMetaEntry;

typedef struct ToolkitUseInfo {
    char *Mode;
    int RecordsImported;
} ToolkitUseInfo;

typedef struct MusicStatsCacheMeta {
    char *Handle;
    char *DID;
    char *Collection;
    char *PDS;
    char *TZ;
    char *StatusCollection;
    char *StatusRKey;
    int RecordCount;
    int Skipped;
    int InvalidDurations;
    Time SyncedAt;
    char *ToolkitMode;
    int ToolkitImported;
} MusicStatsCacheMeta;

typedef struct MusicStatsDataCache {
    int Version;
    MusicStatsCacheMeta Meta;
    StringMap Artists;   /* ArtistRecord* */
    StringMap Albums;    /* AlbumRecord* */
    StringMap Tracks;    /* TrackRecord* */
    PlayVec Plays;
    StringMap Known;     /* true=(void*)1, false=NULL, presence via map_has */
    StringMap Lyrics;    /* LyricsRecord* */
    StringMap YouTube;   /* YtMeta* */
    GenreCache *Genres;
    bool LegacySchema;
} MusicStatsDataCache;

typedef struct Overview {
    int Plays;
    double TotalTime;
    int UniqueArtists;
    int UniqueTracks;
    int UniqueAlbums;
    int DaysTracked;
    int ActiveDays;
    double AvgPlaysPerDay;
    double AvgTimePerDay;
    double AvgTrackLength;
    double ReplayRate;
    double Top5ArtistShare;
    Time FirstPlay;
    Time LastPlay;
} Overview;

typedef struct KPI {
    char *Label;
    char *Value;
    char *Sub;
    bool Accent;
    bool Small;
} KPI;

typedef struct ArtistStat {
    char *Name;
    int Plays;
    double Time;
    int Tracks;
    int Albums;
    double Share;
    double TimeShare;
    double Bar;
} ArtistStat;

typedef struct AlbumStat {
    char *Key;
    char *Name;
    char *Artist;
    char *ArtistName;
    char *Release;
    int Plays;
    double Time;
    int Tracks;
    double Share;
    double TimeShare;
    double Bar;
    char *Artwork;
} AlbumStat;

typedef struct TrackStat {
    char *Key;
    char *AlbumKey;
    char *Name;
    char *Artist;
    char *ArtistName;
    char *Album;
    char *Release;
    int Plays;
    double Time;
    Time First;
    Time Last;
    double Share;
    double TimeShare;
    double Bar;
    char *Artwork;
    char *Source;
    char *SourceURL;
} TrackStat;

typedef struct RepeatStat {
    char *Key;
    char *AlbumKey;
    char *Name;
    char *Artist;
    char *ArtistName;
    char *Album;
    char *Release;
    int Plays;
    double Time;
    int Days;
    int RepeatDays;
    int RepeatPlays;
    int BestDayPlays;
    Time First;
    Time Last;
    Time BestDay;
    double Bar;
    char *Artwork;
    char *Source;
    char *SourceURL;
} RepeatStat;

typedef struct Bucket {
    char *Label;
    int Plays;
    double Time;
    double Share;
    double Bar;
    bool ShowLabel;
    char *Title;
} Bucket;

typedef struct MusicStatsDayStat {
    Time Date;
    int Plays;
    double Time;
    int Artists;
    int Tracks;
    int NewArtists;
    int NewTracks;
    Time First;
    Time Last;
    int Level;
    char *Title;
} MusicStatsDayStat;

typedef struct MusicStatsHeatCell {
    bool Empty;
    char *Date;
    int Day;
    int Plays;
    double Time;
    int Level;
    char *Title;
} MusicStatsHeatCell;

typedef struct MusicStatsHeatYear {
    int Year;
    MusicStatsHeatCellVec Cells;
    int Weeks;
    int Plays;
    int Active;
    bool Default;
} MusicStatsHeatYear;

typedef struct MonthStat {
    char *Label;
    int Plays;
    double Time;
    int Artists;
    int Tracks;
    double Bar;
    char *Title;
} MonthStat;

typedef struct ClientStat {
    char *Name;
    int Plays;
    double Time;
    double Share;
    int Color;
} ClientStat;

typedef struct Highlight {
    char *Label;
    char *Value;
    char *Detail;
    bool Accent;
} Highlight;

typedef struct PlayRow {
    Time Played;
    char *Track;
    char *Artist;
    char *ArtistName;
    char *Album;
    char *Release;
    char *Client;
    double Duration;
    char *URI;
    char *TrackKey;
    char *AlbumKey;
    char *Artwork;
    char *Source;
    char *SourceURL;
} PlayRow;

typedef struct OnThisDayYear {
    int Year;
    int YearsAgo;
    char *Ago;
    int Plays;
    double Time;
    int UniqueArtists;
    int UniqueTracks;
    PlayRowVec Rows;
} OnThisDayYear;

typedef struct LyricLine {
    char *Text;
    char *Tone;
    double Inset;
    double Scale;
} LyricLine;

typedef struct LyricSong {
    char *Track;
    char *Artist;
    LyricLineVec Lines;
} LyricSong;

typedef struct PlaylistSummary {
    char *Title;
    char *Eyebrow;
    char *Description;
    char *URL;
    char *TracksURL;
    char *Artwork;
    int TrackCount;
    double TotalTime;
    StrVec Preview;
} PlaylistSummary;

typedef struct DaylistLink {
    char *Date;
    char *Label;
    char *URL;
} DaylistLink;

typedef struct PlaylistTrack {
    int Rank;
    char *Name;
    char *Artist;
    char *Album;
    char *URL;
    char *Artwork;
    int Plays;
    double Length;
    char *LengthLabel;
    char *Detail;
    Time Last;
    char *LastLabel;
} PlaylistTrack;

typedef struct Playlist {
    char *Kind;
    char *Slug;
    char *Title;
    char *Heading;
    char *Eyebrow;
    char *Description;
    char *DateKey;
    int TrackCount;
    double TotalTime;
    char *TotalTimeText;
    char *GeneratedText;
    PlaylistTrackVec Tracks;
    char *CSSPath;
    char *HomeURL;
    char *RawTracksURL;
    bool HasArtwork;
} Playlist;

typedef struct PlaylistTrackData {
    char *Key;
    char *AlbumKey;
    char *Name;
    char *Artist;
    char *ArtistName;
    StrVec ArtistNames;
    char *Album;
    char *Release;
    char *Source;
    char *SourceURL;
    char *TrackLastFM;
    int Plays;
    double Time;
    double Duration;
    Time Last;
    StringMap Days;
    int DayPlays;
    int ContextPlays;
    int SameWeekdayDaypart;
    int SameWeekday;
    int SameDaypart;
    int Recent;
    int PriorPlays;
    double Score;
    char *Detail;
} PlaylistTrackData;

typedef struct PlaylistConfig {
    char *OutputPath;
    char *Dir;
    char *ArtworkDir;
    Time Now;
    bool RefreshToday;
    bool RebuildAll;
    GenreCache *Genres;
    StringMap ArtworkEntries; /* key -> ArtworkEntry* */
    StringMap LastFMLinks;
} PlaylistConfig;

typedef struct ArtworkEntry {
    char *File;
    char *Source;
    char *SourceURL;
    bool Missing;
    Time CheckedAt;
} ArtworkEntry;

typedef struct ArtworkResult {
    StringMap Files;      /* key -> char* url */
    StringMap LocalPaths; /* key -> char* path */
    StringMap Entries;    /* key -> ArtworkEntry* */
    int Total;
    int Fetched;
    int Cached;
    int Missing;
    StrVec Sources;
    char *DirLabel;
} ArtworkResult;

typedef struct MusicStatsPageData {
    char *Title;
    char *Handle;
    char *DID;
    char *Collection;
    char *ATURI;
    char *PDS;
    char *TZLabel;
    Time GeneratedAt;
    int RecordCount;
    int Skipped;
    int InvalidDurations;
    bool Empty;
    bool Live;
    char *StatusCollection;
    char *StatusRKey;
    char *StatusATURI;
    char *LiveStatusURL;
    char *LiveArtworkJSON;

    bool ArtworkEnabled;
    int ArtworkCount;
    int ArtworkCached;
    int ArtworkFetched;
    int ArtworkMissing;
    StrVec ArtworkSources;
    char *ArtworkDirLabel;

    bool LastFMEnabled;
    StringMap LastFMLinks;
    int LastFMLinkCount;
    int LastFMVerified;
    int LastFMCached;
    int LastFMMissing;
    int LastFMUnknown;
    char *LastFMCacheLabel;

    char *ThemeCSS;
    char *ThemeColorLight;
    char *ThemeColorDark;
    char *ThemeFrom;

    Overview Overview;
    KPIVec KPIs;

    ArtistStatVec TopArtists;
    ArtistStatVec AllArtists;
    AlbumStatVec TopAlbums;
    AlbumStatVec AllAlbums;
    TrackStatVec TopTracks;
    TrackStatVec AllTracks;

    RepeatStatVec Repeats;
    RepeatStatVec AllRepeats;
    int RepeatPlays;

    MusicStatsDayStatVec Days;
    MusicStatsHeatYearVec HeatYears;
    BucketVec Weekdays;
    BucketVec Hours;
    MonthStatVec Months;
    BucketVec Durations;

    ClientStatVec Clients;
    ClientStatVec ClientSegments;

    HighlightVec Highlights;
    OnThisDayYearVec OnThisDay;
    int OnThisDayPlays;
    PlayRowVec Recent;
    PlayRowVec FullLog;
    bool HasFullLog;
    bool HasLog;
    char *LogURL;

    LyricSongVec LyricSongs;
    int LyricLinesShown;
    int LyricDistinct;
    int LyricPlays;
    int LyricTracks;
    StrVec LyricSources;

    bool PlaylistsEnabled;
    PlaylistSummaryVec Playlists;
    PlaylistSummaryVec ArtistPlaylists;
    PlaylistSummaryVec GenrePlaylists;
    DaylistLinkVec DaylistArchive;

    int ReviewYear;
    char *ReviewURL;
} MusicStatsPageData;

typedef struct YearReviewStat {
    char *Label;
    char *Value;
    char *Detail;
} YearReviewStat;

typedef struct YearReviewMonth {
    char *Label;
    char *Title;
    int Plays;
    double Seconds;
    double Bar;
    char *TopTrackName;
    char *TopTrackArtist;
    char *TopTrackImage;
    char *TopTrackURL;
    int TopTrackPlays;
} YearReviewMonth;

typedef struct YearReviewLink {
    int Year;
    char *Class;
} YearReviewLink;

typedef struct {
    int Year;
    int PreviousYear;
    char *Title;
    char *Handle;
    char *TZLabel;
    Time GeneratedAt;
    bool Empty;
    bool HasPrevious;
    size_t Plays;
    double Seconds;
    int UniqueArtists;
    int UniqueTracks;
    int UniqueAlbums;
    int ActiveDays;
    int PreviousPlays;
    int NewArtists;
    int NewTracks;
    int NewAlbums;
    int RepeatPlays;
    char *ThemeCSS;
    char *ThemeColorLight;
    char *ThemeColorDark;
    char *ThemeFrom;
    char *TopTrackName;
    char *TopTrackArtist;
    char *TopTrackAlbum;
    char *TopTrackRelease;
    char *TopTrackImage;
    char *TopTrackURL;
    char *TopTrackArtistURL;
    int TopTrackPlays;
    double TopTrackSeconds;
    bool HasPlaylist;
    int PlaylistTracks;
    double PlaylistSeconds;
    YearReviewMetricVec Metrics;
    YearReviewStatVec Highlights;
    YearReviewMonthVec Months;
    YearReviewItemVec TopArtists;
    YearReviewItemVec TopAlbums;
    YearReviewItemVec TopTracks;
    LyricSongVec LyricSongs;
    YearReviewFirstVec Firsts;
    YearReviewLinkVec ArchiveYears;
    YearReviewItemVec ReturningArtists;
    YearReviewItemVec DroppedArtists;
    YearReviewItemVec AllYearTracks;
    YearReviewItemVec OneSeasonTracks;
    YearReviewItemVec StayingArtists;
} MusicStatsYearReview;

typedef struct PageMeta {
    char *Handle;
    char *DID;
    char *Collection;
    char *ATURI;
    char *PDS;
    char *TZLabel;
    Time GeneratedAt;
    int RecordCount;
    int Skipped;
    int InvalidDurations;
    bool Live;
    char *StatusCollection;
    char *StatusRKey;
} PageMeta;

typedef struct MusicStatsOptions {
    char *at;
    char *repo;
    char *collection;
    char *pds;
    char *out;
    char *tz;
    char *title;
    int top;
    int recent;
    bool full_log;
    int max_records;
    bool incremental;
    bool full_fetch;
    int64_t timeout_ns;
    bool quiet;
    bool version;
    bool live;
    char *status_collection;
    char *status_rkey;
    bool offline;
    char *cache;
    bool lastfm;
    char *lastfm_api_key;
    bool lastfm_refresh;
    bool artwork;
    char *artwork_dir;
    bool artwork_refresh;
    bool try_missig_art;
    bool try_missing_art;
    bool dynamic_theme;
    char *jellyfin_url;
    char *jellyfin_key;
    bool lyrics;
    int lyrics_top;
    bool lyrics_refresh;
    bool playlists;
    char *playlists_dir;
    bool daylist_refresh;
    bool daylist_rebuild_all;
    bool genre_refresh;
    bool youtube;
    char *audiodb_key;
    char *discogs_token;

    bool tz_was_set;
    bool status_collection_was_set;
    bool status_rkey_was_set;
} MusicStatsOptions;

typedef struct DurationFix {
    char *URI;
    char *RKey;
    char *TrackName;
    char *TrackID;
    int64_t Duration;
    JVal *Value;
} DurationFix;

typedef struct GenreResult {
    GenreCache *Entries;
    int Total;
    int Cached;
    int Jellyfin;
    int Fallback;
    int Missing;
    int Unresolved;
} GenreResult;

/* ---------- util ---------- */
char *t_lower(const char *s);
bool t_equal_fold(const char *a, const char *b);
char *t_safe(const char *s);
char *t_path_base(const char *p);
char *t_path_join(const char *a, const char *b);
char *t_rel_url(const char *from_dir, const char *target);
bool t_file_exists(const char *path);
bool t_write_atomic(const char *path, const void *data, size_t len, char **err);
bool t_mkdir_all(const char *path);
char *t_read_file(const char *path, size_t *len_out);
char *t_format_offset(int offset);
char *t_go_date(Time t);
char *t_go_day(Time t);
char *t_go_datetime(Time t);
char *t_go_month(Time t);
char *t_go_timeofday(Time t);
char *t_go_shorttime(Time t);
char *t_go_weekday(Time t);
char *t_go_month_year(Time t);
char *t_go_monthday(Time t);
char *t_go_heatday(Time t);
char *t_num(long long n);
char *t_dur(double seconds);
char *t_trackdur(double seconds);
char *t_pct(double v);
char *t_float(double v, int digits);
char *t_css_w(double pct);
char *t_css_h(double pct);
char *t_printf2(double v);
char *t_go_iso(Time t);
Time t_now_time(void);
Time t_time_from_unix(int64_t sec);
Time t_date_local(int y, int m, int d);
Time t_date_local_hms(int y, int m, int d, int hh, int mm, int ss);
Time t_add_days(Time t, int days);
Time t_add_months(Time t, int months);
Time t_add_seconds(Time t, double secs);
Time t_add_ns(Time t, int64_t ns);
Time t_civil_utc(int y, int m, int d);
int t_local_year(Time t), t_local_month(Time t), t_local_day(Time t), t_local_hour(Time t), t_local_min(Time t), t_local_sec(Time t);
int t_local_wday(Time t); /* Sunday=0 like Go */
int t_yday(Time t);
double t_since_seconds(Time t); /* time.Since(t).Seconds() */
bool t_time_zero(Time t);
char *t_date_key(Time t);
char *t_month_key(Time t);
char *t_cache_id(const char *prefix, const char *value);
char *t_artist_cache_id(const char *name);
char *t_album_cache_id(const char *key);
char *t_track_cache_id(const char *key);
char *t_norm_match(const char *s);
char *t_normalize_art_name(const char *s);
double t_art_name_score(const char *want, const char *candidate);
char *t_clean_genre_list(const StrVec *in, size_t *count_out);
char *t_clean_tracklist_field(const char *value);
double t_percent(double part, double whole);
int t_duration_bucket_index(double d);
int t_heat_level(int plays, int max);
double t_clamp(double v, double lo, double hi);
void t_json_write_string(Buffer *b, const char *s);
void t_json_indent(Buffer *b, int depth);
char *t_json_map_strings(const StringMap *m);
char *t_jellyfin_base_url(const char *url);
char *t_lastfm_artist_key(const char *name);
char *t_lastfm_album_key(const char *credit, const char *album);
char *t_lastfm_track_key(const char *credit, const char *album, const char *track);
char *t_lastfm_artist_url(const char *name);
char *t_lastfm_album_url(const char *artist, const char *album);
char *t_lastfm_track_url(const char *artist, const char *album, const char *track);
int t_utf8_runes(const char *s);
int t_utf8_decode(const char *s, size_t len, unsigned *cp, int *bytes);
bool t_is_letter(unsigned cp);
bool t_is_digit(unsigned cp);
bool t_is_mark(unsigned cp);
bool t_is_punct_or_symbol(unsigned cp);
int t_script_kind(unsigned cp);
char *t_lower_utf8(const char *s);
char *t_trim_chars(const char *s, const char *chars);
int t_compare_time(Time a, Time b);
static inline bool t_before(Time a, Time b) { return t_compare_time(a, b) < 0; }
static inline bool t_after(Time a, Time b) { return t_compare_time(a, b) > 0; }

/* map helpers */
void map_set_cstr(StringMap *m, const char *key, const char *val);
const char *map_get_cstr(const StringMap *m, const char *key);
void map_set_bool(StringMap *m, const char *key, bool val);
bool map_get_bool(const StringMap *m, const char *key, bool *found);
void map_set_owned(StringMap *m, const char *key, void *val);

/* ---------- json/cache ---------- */
MusicStatsDataCache *musicStats_cache_new_empty(void);
void musicStats_cache_free(MusicStatsDataCache *c);
bool musicStats_cache_load(const char *path, MusicStatsDataCache **out, char **err);
bool musicStats_cache_save(const char *path, MusicStatsDataCache *c, char **err);
MusicStatsDataCache *musicStats_cache_expand(MusicStatsDataCache *file);
MusicStatsDataCache *musicStats_cache_build(MusicStatsCacheMeta meta, PlayVec *plays, StringMap *links, StringMap *known,
                            StringMap *artwork, MusicStatsDataCache *old);
void musicStats_merge_cached_metadata(PlayVec *plays, const PlayVec *cached);
PlayVec *musicStats_merge_incremental_plays(const PlayVec *cached, const PlayVec *fresh);
void musicStats_apply_youtube_cache(const StringMap *youtube, PlayVec *plays);
void musicStats_store_artwork_metadata(PlayVec *plays, const StringMap *entries);
GenreCache *musicStats_genre_new(void);
GenreCache *musicStats_genre_clone(const GenreCache *c);
GenreCache *musicStats_genre_normalize(GenreCache *c);
bool musicStats_genre_fresh(const GenreRecord *rec, bool refresh, double retry_seconds);
bool musicStats_genre_for(const GenreCache *c, const char *track_id, const char *album_id,
                    const StrVec *artist_ids, StrVec *out, const char **source, const char **source_id);
char *t_clean_genre_list_strs(char **items, size_t n, size_t *count_out);
bool musicStats_artwork_cache_load(const char *dir, StringMap *entries, char **err);
bool musicStats_artwork_cache_save(const char *dir, const StringMap *entries, char **err);
bool musicStats_lyrics_load_map(const JVal *obj, StringMap *out);
bool musicStats_genres_load(const JVal *obj, GenreCache **out);

/* ---------- net ---------- */

struct HttpResult {
    Buffer body;
    int status;
    StringMap headers;
};
void musicStats_sleep_seconds(double seconds);
char *musicStats_shell_quote(const char *s);
bool musicStats_http_get(MusicStatsHttp *hc, const char *url, const char *accept, const StringMap *headers,
                   const char *user_agent, bool retry, Buffer *body, int *status, StringMap *resp_headers, char **err);
bool musicStats_http_post(MusicStatsHttp *hc, const char *url, const char *body_json, const StringMap *headers,
                    Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err);
bool musicStats_http_delete(MusicStatsHttp *hc, const char *url, const StringMap *headers,
                      Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err);
bool musicStats_get_json(MusicStatsHttp *hc, const char *url, const char *accept, const StringMap *headers, JVal **out, char **err);
bool musicStats_get_json_headers(MusicStatsHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err);
bool musicStats_get_json_no_retry(MusicStatsHttp *hc, const char *url, JVal **out, int *status, StringMap *rh, char **err);
bool musicStats_fetch_plays(MusicStatsHttp *hc, const char *pds, const char *repo, const char *collection,
                      int max_records, bool quiet, StringMap *stop_at,
                      PlayVec **plays, int *skipped, int *invalid_durations, char **err);
bool musicStats_fetch_toolkit_use(MusicStatsHttp *hc, const char *pds, const char *repo, bool quiet,
                            ToolkitUseInfo *info, char **err);
StringMap *musicStats_enrich_youtube(MusicStatsHttp *hc, PlayVec *plays, StringMap *cache, bool quiet);
void musicStats_stable_sort_plays(PlayVec *v);

typedef struct ArtworkConfig {
    char *Dir;
    char *Prefix;
    char *JellyfinURL;
    char *JellyfinKey;
    char *AudioDBKey;
    char *DiscogsToken;
    StringMap *YouTube;
    bool Refresh;
    bool OnlyMissing;
    bool Offline;
    double RetryAfter;
    bool Quiet;
    int Workers;
} ArtworkConfig;

bool musicStats_resolve_artwork(MusicStatsHttp *hc, ArtworkConfig *cfg, const PlayVec *plays,
                          ArtworkResult *result, char **err);
void musicStats_apply_artwork(MusicStatsPageData *page, ArtworkResult *result);
void musicStats_apply_artwork_theme(MusicStatsPageData *page, ArtworkResult *result, const PlayVec *plays);
bool musicStats_extract_artwork_theme(const char *path, double *hue, double *sat, double *hue2, double *sat2);

typedef struct LyricsConfig {
    char *JellyfinURL;
    char *JellyfinKey;
    int TopN;
    bool Offline;
    bool Refresh;
    bool Quiet;
    bool LrclibBlocked;
} LyricsConfig;

typedef struct LyricsResult {
    StringMap Entries;
    LyricSongVec Songs;
    int Distinct;
    int Plays;
    int Tracks;
    StrVec Sources;
} LyricsResult;

bool musicStats_jellyfin_find_audio_id(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                                 const char *track, const char *artist, const char *album,
                                 bool prefer_lyrics, char **id_out, char **err);
bool musicStats_resolve_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const PlayVec *plays, StringMap *cached, LyricsResult *result);
int musicStats_fetch_year_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const PlayVec *plays, int year,
                           StringMap *entries, int max_songs);
void musicStats_apply_lyrics(MusicStatsPageData *page, LyricsResult *result);
void musicStats_build_year_lyrics(const PlayVec *plays, int year, StringMap *cached, int max_songs,
                            LyricSongVec *songs_out, int *distinct_out);

typedef struct LastfmConfig {
    char *APIKey;
    char *DiscogsToken;
    StringMap *Known;
    StringMap *CachedLinks;
    bool Offline;
    bool Refresh;
    bool Quiet;
    int CacheVersion;
    int Workers;
} LastfmConfig;

typedef struct LastfmResult {
    StringMap Links;
    int Verified;
    int Cached;
    int Missing;
    int Unknown;
    int Skipped;
} LastfmResult;

bool musicStats_resolve_lastfm(MusicStatsHttp *hc, LastfmConfig *cfg, MusicStatsPageData *page, LastfmResult *result);
void musicStats_apply_lastfm(MusicStatsPageData *page, LastfmResult *result, const char *cache_path);
typedef void (*MusicStatsParallelFn)(void *ctx, size_t index);
void musicStats_parallel_for(size_t count, int workers, MusicStatsParallelFn fn, void *ctx);
StringMap *musicStats_cached_lastfm_links(const PlayVec *plays);
StringMap *musicStats_cached_lastfm_link_map(const PlayVec *plays);
StringMap *musicStats_known_from_cache(MusicStatsDataCache *c);

typedef struct GenreConfig {
    char *JellyfinURL;
    char *JellyfinKey;
    char *AudioDBKey;
    bool Offline;
    bool Refresh;
    bool Quiet;
    int Workers;
} GenreConfig;
GenreResult musicStats_resolve_genres(MusicStatsHttp *hc, GenreConfig *cfg, const PlayVec *plays, GenreCache *cached);

/* ---------- stats/playlists ---------- */
MusicStatsPageData *musicStats_build_page(PlayVec *plays, PageMeta *m, int topN, int recentN, bool fullLog, const char *title);
void musicStats_page_free(MusicStatsPageData *p);
MusicStatsYearReview *musicStats_build_year_review(const PlayVec *plays, const char *handle, int year,
                                       const char *tz_label, const char *art_prefix,
                                       const MusicStatsPageData *page);
void musicStats_apply_year_review_theme(MusicStatsYearReview *review, const char *art_dir);
bool musicStats_generate_year_playlist(const PlayVec *plays, int year, const char *review_dir,
                                 const char *output_path, const char *artwork_dir,
                                 const StringMap *artwork_entries, const StringMap *lastfm_links,
                                 int *track_count_out, double *total_time_out, char **err);
bool musicStats_generate_playlists(const PlayVec *plays, PlaylistConfig *cfg, PlaylistSummaryVec *summaries,
                             PlaylistSummaryVec *artist_playlists, PlaylistSummaryVec *genre_playlists,
                             DaylistLinkVec *daylist_archive, char **dir_label, char **err);

typedef struct PlaylistExportConfig {
    char *URL;
    char *Key;
    char *OutDir;
    char *PlaylistsDir;
    char *Include;
    char *Exclude;
    bool LatestDaylistOnly;
    bool Refresh;
    bool DryRun;
    bool Quiet;
} PlaylistExportConfig;

typedef struct PlaylistExportResult {
    int Created, Updated, Unchanged, Skipped, Removed, Protected, Found, Missing;
} PlaylistExportResult;

bool musicStats_export_jellyfin_playlists(MusicStatsHttp *hc, const PlaylistExportConfig *cfg,
                                    PlaylistExportResult *result, char **err);

/* ---------- render ---------- */
typedef struct MusicStatsLogPage {
    const MusicStatsPageData *Source;
    char *DataJSON;
    StrVec Years;
    StrVec Artists;
    char *BackURL;
    int Count;
} MusicStatsLogPage;

bool musicStats_write_page(const char *path, MusicStatsPageData *page, char **err);
bool musicStats_write_log_page(const char *path, MusicStatsPageData *page, const char *back_url, const char *art_prefix, char **err);
bool musicStats_write_year_review(const char *path, MusicStatsYearReview *review, const char *back_url, char **err);
bool musicStats_render_playlist_page(Playlist *pl, Buffer *out);
char *musicStats_format_tracklist(const char *title, const PlaylistTrackVec *tracks);

#endif
