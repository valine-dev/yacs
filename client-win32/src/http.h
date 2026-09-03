/* yacs-win32 -- http.h
 * Minimal WinInet wrapper. Works with the plain system HTTP stack
 * (available since IE3 / NT4, so fine on Windows 2000/XP).
 * Released under the MIT License.
 */
#ifndef YACS_HTTP_H
#define YACS_HTTP_H

#include <stddef.h>

typedef struct {
    long   status;      /* HTTP status code, 0 on transport failure */
    char*  body;        /* NUL-terminated response body (may contain NULs) */
    size_t body_len;
    char*  final_url;   /* URL after redirects, if available */
} http_resp;

void http_resp_free(http_resp* r);

/*
 * Perform a blocking HTTP request.
 *   url           : absolute URL, e.g. "http://host:port/path?q=1"
 *   method        : "GET" / "POST" / ...
 *   extra_headers : CRLF-terminated extra headers, or NULL
 *   body/body_len : request body, may be NULL/0
 *   recv_timeout_ms: receive timeout for this request (long-poll uses ~40s)
 * Returns 1 on a completed HTTP exchange (check r->status), 0 on failure.
 */
int http_request(const char* url, const char* method,
                 const char* extra_headers,
                 const char* body, size_t body_len,
                 long recv_timeout_ms, http_resp* out);

/* Abort all in-flight requests by dropping the shared Internet handle. */
void http_abort(void);

#endif
