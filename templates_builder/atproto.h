#ifndef ATPROTO_H
#define ATPROTO_H

#include "musicStats.h"

typedef struct AtSession {
    char *AccessJwt;
    char *RefreshJwt;
    char *Handle;
    char *DID;
} AtSession;

typedef struct AtRepoRecord {
    char *URI;
    char *RKey;
    JVal *Value;
} AtRepoRecord;

VEC_DECL(AtRepoRecordVec, AtRepoRecord);

void at_session_free(AtSession *sess);
bool atproto_create_session(MusicStatsHttp *hc, const char *pds, const char *handle,
                            const char *password, AtSession *sess, char **err);
bool atproto_post_authed(MusicStatsHttp *hc, const char *pds, AtSession *sess,
                         const char *method, const char *body_json, char **err);
bool atproto_fetch_collection_records(MusicStatsHttp *hc, const char *pds, const char *did,
                                      const char *collection, bool quiet,
                                      AtRepoRecordVec *out, char **err);
void atproto_records_free(AtRepoRecordVec *records);
void atproto_records_sort_rkey_desc(AtRepoRecordVec *records);
char *atproto_handle_for_did(MusicStatsHttp *hc, const char *did);

void musicStats_parse_at_uri(const char *raw, char **repo, char **collection, char **err);
bool musicStats_resolve_identity(MusicStatsHttp *hc, const char *repo, const char *pds_override,
                           char **did, char **handle, char **pds, char **err);

#endif
