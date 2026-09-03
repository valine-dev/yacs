/* yacs-win32 -- util.c
 * Portable helpers. Pure C99: compile-friendly on both the MinGW
 * cross toolchain and the host compiler (for unit tests).
 * Released under the MIT License.
 */
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ---------- allocation ---------- */

void* xmalloc(size_t n)
{
    void* p = malloc(n ? n : 1);
    if (!p)
        abort();
    return p;
}

void* xrealloc(void* p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        abort();
    return p;
}

char* xstrdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char*  r = xmalloc(n);
    memcpy(r, s, n);
    return r;
}

/* ---------- sbuf ---------- */

sbuf* sb_new(void)
{
    sbuf* b = xmalloc(sizeof(sbuf));
    b->cap = 64;
    b->len = 0;
    b->p = xmalloc(b->cap);
    b->p[0] = 0;
    return b;
}

void sb_free(sbuf* b)
{
    if (b) {
        free(b->p);
        free(b);
    }
}

static void sb_grow(sbuf* b, size_t need)
{
    if (b->len + need + 1 > b->cap) {
        while (b->len + need + 1 > b->cap)
            b->cap *= 2;
        b->p = xrealloc(b->p, b->cap);
    }
}

void sb_putc(sbuf* b, char c)
{
    sb_grow(b, 1);
    b->p[b->len++] = c;
    b->p[b->len] = 0;
}

void sb_putn(sbuf* b, const char* s, size_t n)
{
    sb_grow(b, n);
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

void sb_puts(sbuf* b, const char* s)
{
    sb_putn(b, s, strlen(s));
}

void sb_printf(sbuf* b, const char* fmt, ...)
{
    va_list ap;
    int     n;
    char    tmp[1024];

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n < sizeof(tmp)) {
        sb_putn(b, tmp, (size_t)n);
    } else {
        char* big = xmalloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        sb_putn(b, big, (size_t)n);
        free(big);
    }
}

char* sb_take(sbuf* b)
{
    char* p;
    if (!b)
        return NULL;
    p = b->p;
    free(b);
    return p;
}

/* ---------- base64 ---------- */

static const char B64C[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char* b64_encode(const unsigned char* data, size_t len)
{
    sbuf* b = sb_new();
    size_t i;
    for (i = 0; i + 2 < len; i += 3) {
        unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i + 1] << 8) | data[i + 2];
        sb_putc(b, B64C[(v >> 18) & 63]);
        sb_putc(b, B64C[(v >> 12) & 63]);
        sb_putc(b, B64C[(v >> 6) & 63]);
        sb_putc(b, B64C[v & 63]);
    }
    if (i < len) {
        unsigned v = (unsigned)data[i] << 16;
        int rem = (int)(len - i);
        if (rem == 2)
            v |= (unsigned)data[i + 1] << 8;
        sb_putc(b, B64C[(v >> 18) & 63]);
        sb_putc(b, B64C[(v >> 12) & 63]);
        sb_putc(b, rem == 2 ? B64C[(v >> 6) & 63] : '=');
        sb_putc(b, '=');
    }
    return sb_take(b);
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int b64_decode(const char* in, size_t inlen,
               unsigned char** out, size_t* outlen)
{
    unsigned  acc = 0;
    int       bits = 0;
    size_t    i, cap = 16, n = 0;
    unsigned char* buf;

    buf = xmalloc(cap);
    for (i = 0; i < inlen; i++) {
        char c = in[i];
        int  v;
        if (c == '=')
            break;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        v = b64_val(c);
        if (v < 0) {
            free(buf);
            return 0;
        }
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n == cap) {
                cap *= 2;
                buf = xrealloc(buf, cap);
            }
            buf[n++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    *out = buf;
    *outlen = n;
    return 1;
}

/* ---------- url encode / decode ---------- */

char* url_encode(const char* s)
{
    sbuf* b = sb_new();
    const unsigned char* p = (const unsigned char*)s;
    for (; *p; p++) {
        unsigned char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            sb_putc(b, (char)c);
        } else {
            char tmp[4];
            sprintf(tmp, "%%%02X", c);
            sb_puts(b, tmp);
        }
    }
    return sb_take(b);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

char* url_decode(const char* s)
{
    sbuf* b = sb_new();
    const char* p = s;
    while (*p) {
        if (*p == '+') {
            sb_putc(b, ' ');
            p++;
        } else if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            sb_putc(b, (char)((hexval(p[1]) << 4) | hexval(p[2])));
            p += 3;
        } else {
            sb_putc(b, *p++);
        }
    }
    return sb_take(b);
}

/* ---------- html to text ---------- */

static size_t utf8_put(char* dst, unsigned int cp)
{
    if (cp < 0x80) {
        dst[0] = (char)cp;
        return 1;
    } else if (cp < 0x800) {
        dst[0] = (char)(0xC0 | (cp >> 6));
        dst[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp < 0x10000) {
        dst[0] = (char)(0xE0 | (cp >> 12));
        dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else {
        dst[0] = (char)(0xF0 | (cp >> 18));
        dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
}

/* Decode entities in place; returns new length. */
static size_t decode_entities(char* s, size_t n)
{
    size_t r = 0, w = 0;
    static const struct { const char* name; char c; } named[] = {
        { "amp;",  '&' }, { "lt;",   '<' }, { "gt;",   '>' },
        { "quot;", '"' }, { "apos;", '\'' }, { "nbsp;", ' ' },
    };
    while (r < n) {
        if (s[r] == '&') {
            int matched = 0;
            size_t k;
            for (k = 0; k < sizeof(named) / sizeof(named[0]); k++) {
                size_t l = strlen(named[k].name);
                if (r + 1 + l <= n && memcmp(s + r + 1, named[k].name, l) == 0) {
                    s[w++] = named[k].c;
                    r += 1 + l;
                    matched = 1;
                    break;
                }
            }
            if (matched)
                continue;
            if (r + 2 < n && s[r + 1] == '#') {
                unsigned int cp = 0;
                int any = 0;
                if (s[r + 2] == 'x' || s[r + 2] == 'X') {
                    size_t j = r + 3;
                    while (j < n && hexval(s[j]) >= 0) {
                        cp = cp * 16 + (unsigned)hexval(s[j]);
                        j++;
                        any = 1;
                    }
                    if (any && j < n && s[j] == ';') {
                        w += utf8_put(s + w, cp);
                        r = j + 1;
                        continue;
                    }
                } else {
                    size_t j = r + 2;
                    while (j < n && s[j] >= '0' && s[j] <= '9') {
                        cp = cp * 10 + (unsigned)(s[j] - '0');
                        j++;
                        any = 1;
                    }
                    if (any && j < n && s[j] == ';') {
                        w += utf8_put(s + w, cp);
                        r = j + 1;
                        continue;
                    }
                }
            }
            /* fall through: plain '&' */
        }
        s[w++] = s[r++];
    }
    return w;
}

char* html_to_text(const char* html)
{
    sbuf* b = sb_new();
    const char* p = html;
    size_t n;

    /* pass 1: strip tags */
    while (*p) {
        if (*p == '<') {
            const char* q = strchr(p, '>');
            if (!q)
                break;
            p = q + 1;
        } else {
            sb_putc(b, *p++);
        }
    }
    /* pass 2: entities (in place) */
    n = decode_entities(b->p, b->len);
    b->p[n] = 0;
    b->len = n;
    /* pass 3: \n -> \r\n */
    {
        size_t nl = 0, i;
        for (i = 0; i < n; i++)
            if (b->p[i] == '\n')
                nl++;
        if (nl) {
            char* out = xmalloc(n + nl + 1);
            size_t w = 0;
            for (i = 0; i < n; i++) {
                if (b->p[i] == '\n')
                    out[w++] = '\r';
                out[w++] = b->p[i];
            }
            out[w] = 0;
            free(b->p);
            b->p = out;
            b->len = w;
        }
    }
    return sb_take(b);
}

/* ---------- json escaping ---------- */

char* json_escape(const char* s)
{
    sbuf* b = sb_new();
    const unsigned char* p = (const unsigned char*)s;
    for (; *p; p++) {
        unsigned char c = *p;
        switch (c) {
        case '"':  sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\b': sb_puts(b, "\\b");  break;
        case '\f': sb_puts(b, "\\f");  break;
        case '\n': sb_puts(b, "\\n");  break;
        case '\r': sb_puts(b, "\\r");  break;
        case '\t': sb_puts(b, "\\t");  break;
        default:
            if (c < 0x20) {
                char tmp[8];
                sprintf(tmp, "\\u%04X", c);
                sb_puts(b, tmp);
            } else {
                sb_putc(b, (char)c);
            }
        }
    }
    return sb_take(b);
}

/* ---------- misc ---------- */

long str_find(const char* haystack, const char* needle, size_t from)
{
    size_t lh = strlen(haystack);
    const char* p;
    if (from > lh)
        return -1;
    p = strstr(haystack + from, needle);
    return p ? (long)(p - haystack) : -1;
}

/* ---------- Win32 helpers ---------- */

char* GetDlgItemTextA_alloc(HWND dlg, int idc)
{
    HWND h = GetDlgItem(dlg, idc);
    int len = h ? GetWindowTextLengthA(h) : 0;
    char* r = xmalloc((size_t)len + 1);
    if (h && len > 0)
        GetWindowTextA(h, r, len + 1);
    r[len > 0 ? len : 0] = 0;
    return r;
}
