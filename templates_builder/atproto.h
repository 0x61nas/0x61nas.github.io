#ifndef ATPROTO_H
#define ATPROTO_H

#include "teal.h"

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
char *atproto_xrpc_url(const char *pds, const char *method);
bool atproto_create_session(TealHttp *hc, const char *pds, const char *handle,
                            const char *password, AtSession *sess, char **err);
bool atproto_refresh_session(TealHttp *hc, const char *pds, AtSession *sess, char **err);
bool atproto_post_authed(TealHttp *hc, const char *pds, AtSession *sess,
                         const char *method, const char *body_json, char **err);
bool atproto_download_repo_car(TealHttp *hc, const char *pds, const char *did,
                               Buffer *car_out, char **err);
bool atproto_records_from_car(const unsigned char *car, size_t len, const char *did,
                              const char *collection, bool quiet,
                              AtRepoRecordVec *out, char **err);
bool atproto_fetch_collection_records(TealHttp *hc, const char *pds, const char *did,
                                      const char *collection, bool quiet,
                                      AtRepoRecordVec *out, char **err);
void atproto_records_free(AtRepoRecordVec *records);

void teal_parse_at_uri(const char *raw, char **repo, char **collection, char **err);
bool teal_resolve_identity(TealHttp *hc, const char *repo, const char *pds_override,
                           char **did, char **handle, char **pds, char **err);

#endif
