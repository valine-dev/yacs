/* yacs-win32 -- util.h
 * Portable helpers: growable buffer, base64, URL encode/decode,
 * HTML-to-text, JSON string escaping.
 * Released under the MIT License.
 */
#ifndef YACS_UTIL_H
#define YACS_UTIL_H

#include <stddef.h>

typedef struct {
    char*  p;
    size_t len;
    size_t cap;
} sbuf;

sbuf* sb_new(void);
void  sb_free(sbuf* sb);
void  sb_putc(sbuf* sb, char c);
void  sb_putn(sbuf* sb, const char* s, size_t n);
void  sb_puts(sbuf* sb, const char* s);
void  sb_printf(sbuf* sb, const char* fmt, ...);
/* Hand the internal buffer over to the caller (NUL-terminated). */
char* sb_take(sbuf* sb);

/* Win32 helper: heap copy of a control's text (NUL-terminated). */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
char* GetDlgItemTextA_alloc(HWND dlg, int idc);

void* xmalloc(size_t n);
void* xrealloc(void* p, size_t n);
char* xstrdup(const char* s);

/* base64 (standard alphabet, with padding). Decode skips whitespace. */
char* b64_encode(const unsigned char* data, size_t len);
int   b64_decode(const char* in, size_t inlen,
                 unsigned char** out, size_t* outlen);

/* Percent-encode a UTF-8 string for use in URLs / form bodies. */
char* url_encode(const char* s);
/* Decode '+'-for-space and %XX sequences (query values). */
char* url_decode(const char* s);

/* Strip HTML tags, decode basic entities, convert \n to \r\n. */
char* html_to_text(const char* html);

/* JSON-escape a UTF-8 string (returns string without quotes). */
char* json_escape(const char* s);

/* Index of `needle` in `haystack` at or after `from`, or -1. */
long str_find(const char* haystack, const char* needle, size_t from);

#endif
