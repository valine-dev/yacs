/* yacs-win32 -- yacsapi.h
 * YACS server API: login page (CAPTCHA), /auth handshake and the
 * authenticated JSON endpoints.
 * Released under the MIT License.
 */
#ifndef YACSAPI_H
#define YACSAPI_H

#include <stddef.h>
#include "cJSON.h"

typedef struct {
    char*          identifier; /* CAPTCHA session identifier */
    unsigned char* png;        /* decoded CAPTCHA image (PNG bytes) */
    size_t         png_len;
} yacs_captcha;

void yacs_captcha_free(yacs_captcha* c);

/*
 * Fetch the landing page and extract the CAPTCHA image + identifier.
 * Returns 1 on success. On failure *errmsg (heap) may describe why.
 */
int yacs_get_captcha(const char* base, yacs_captcha* out, char** errmsg);

/*
 * POST /auth with form fields. On success returns 1 and *token_out
 * (heap, NUL-terminated). On failure *errmsg (heap) carries the server's
 * "failed" reason.
 */
int yacs_login(const char* base, const char* nick, const char* phrase,
               const char* captcha_code, const char* identifier,
               char** token_out, char** errmsg);

/*
 * Authenticated GET returning JSON (200 expected). Parses body into
 * *out (cJSON tree, caller frees via cJSON_Delete).
 */
int yacs_api_get(const char* base, const char* nick, const char* token,
                 const char* path_with_query, cJSON** out, char** errmsg);

/* Convenience wrappers around yacs_api_get for the endpoints M1 needs. */
int yacs_get_me(const char* base, const char* nick, const char* token,
                cJSON** out, char** errmsg);
int yacs_get_channels(const char* base, const char* nick, const char* token,
                      cJSON** out, char** errmsg);
int yacs_get_messages(const char* base, const char* nick, const char* token,
                      long channel_id, int count, int offset,
                      cJSON** out, char** errmsg);
int yacs_get_fellows(const char* base, const char* nick, const char* token,
                     cJSON** out, char** errmsg);

#endif
