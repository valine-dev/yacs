/* yacs-win32 -- yacsapi.c
 * YACS server API client.
 * Released under the MIT License.
 */
#include "yacsapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "util.h"

#define REST_TIMEOUT_MS 20000

void yacs_captcha_free(yacs_captcha* c)
{
    if (!c)
        return;
    free(c->identifier);
    free(c->png);
    memset(c, 0, sizeof(*c));
}

/* Build "Authorization: Basic base64(nick:token)\r\n". Heap. */
static char* auth_header(const char* nick, const char* token)
{
    sbuf* raw = sb_new();
    char* b64;
    sbuf* hdr;
    sb_printf(raw, "%s:%s", nick, token);
    b64 = b64_encode((const unsigned char*)raw->p, raw->len);
    sb_free(raw);
    hdr = sb_new();
    sb_printf(hdr, "Authorization: Basic %s\r\n", b64);
    free(b64);
    return sb_take(hdr);
}

static char* join_url(const char* base, const char* path)
{
    sbuf* b = sb_new();
    size_t bl = strlen(base);
    sb_puts(b, base);
    if (bl && base[bl - 1] == '/')
        sb_puts(b, path + (path[0] == '/' ? 1 : 0));
    else
        sb_puts(b, path);
    return sb_take(b);
}

/* Extract a `value="..."`-style attribute; heap copy or NULL. */
static char* extract_attr(const char* html, const char* prefix)
{
    long at = str_find(html, prefix, 0);
    long end;
    size_t plen = strlen(prefix);
    if (at < 0)
        return NULL;
    end = str_find(html, "\"", (size_t)at + plen);
    if (end < 0)
        return NULL;
    {
        size_t len = (size_t)end - (at + plen);
        char* r = xmalloc(len + 1);
        memcpy(r, html + at + plen, len);
        r[len] = 0;
        return r;
    }
}

int yacs_get_captcha(const char* base, yacs_captcha* out, char** errmsg)
{
    http_resp r;
    char* url;
    long b64at, b64end;
    char* b64;
    size_t plen;

    memset(out, 0, sizeof(*out));
    url = join_url(base, "/");
    if (!http_request(url, "GET", NULL, NULL, 0, REST_TIMEOUT_MS, &r)) {
        free(url);
        if (errmsg) *errmsg = xstrdup("Cannot reach server.");
        return 0;
    }
    free(url);

    if (errmsg) *errmsg = NULL;
    if (r.status != 200 || !r.body) {
        if (errmsg) {
            sbuf* b = sb_new();
            sb_printf(b, "Server returned HTTP %ld.", r.status);
            *errmsg = sb_take(b);
        }
        http_resp_free(&r);
        return 0;
    }

    /* <img class="captcha-img" src="data:image/png;base64,XXXX" ...> */
    plen = strlen("data:image/png;base64,");
    b64at = str_find(r.body, "data:image/png;base64,", 0);
    b64end = b64at >= 0 ? str_find(r.body, "\"", (size_t)b64at + plen) : -1;
    if (b64end < 0) {
        if (errmsg) *errmsg = xstrdup("Login page format unexpected.");
        http_resp_free(&r);
        return 0;
    }
    b64 = xmalloc((size_t)(b64end - b64at - (long)plen) + 1);
    memcpy(b64, r.body + b64at + (long)plen,
           (size_t)(b64end - b64at - (long)plen));
    b64[b64end - b64at - (long)plen] = 0;

    if (!b64_decode(b64, strlen(b64), &out->png, &out->png_len)) {
        free(b64);
        if (errmsg) *errmsg = xstrdup("CAPTCHA image decode failed.");
        http_resp_free(&r);
        return 0;
    }
    free(b64);

    /* <input type="hidden" name="identifier" value="UUID"/> */
    out->identifier = extract_attr(
        r.body, "<input type=\"hidden\" name=\"identifier\" value=\"");
    if (!out->identifier) {
        if (errmsg) *errmsg = xstrdup("Login page format unexpected.");
        http_resp_free(&r);
        return 0;
    }

    http_resp_free(&r);
    return 1;
}

int yacs_login(const char* base, const char* nick, const char* phrase,
               const char* captcha_code, const char* identifier,
               char** token_out, char** errmsg)
{
    http_resp r;
    char* url;
    char *en_nick, *en_phrase, *en_captcha, *en_ident;
    sbuf* form;
    long t;

    *token_out = NULL;
    if (errmsg) *errmsg = NULL;
    url = join_url(base, "/auth");

    en_nick = url_encode(nick);
    en_phrase = url_encode(phrase);
    en_captcha = url_encode(captcha_code);
    en_ident = url_encode(identifier);
    form = sb_new();
    sb_printf(form, "nick=%s&phrase=%s&captcha=%s&identifier=%s",
              en_nick, en_phrase, en_captcha, en_ident);
    free(en_nick);
    free(en_phrase);
    free(en_captcha);
    free(en_ident);

    if (!http_request(url, "POST",
                      "Content-Type: application/x-www-form-urlencoded\r\n",
                      form->p, form->len, REST_TIMEOUT_MS, &r)) {
        sb_free(form);
        free(url);
        if (errmsg) *errmsg = xstrdup("Cannot reach server.");
        return 0;
    }
    sb_free(form);
    free(url);

    /* Success: the handoff page embeds data-nick / data-token. */
    t = str_find(r.body ? r.body : "", "data-token=\"", 0);
    if (t >= 0 && r.body) {
        long e = str_find(r.body, "\"", (size_t)t + strlen("data-token=\""));
        if (e > t) {
            size_t pl = strlen("data-token=\"");
            size_t len = (size_t)(e - t - (long)pl);
            char* tok = xmalloc(len + 1);
            memcpy(tok, r.body + t + (long)pl, len);
            tok[len] = 0;
            *token_out = tok;
            http_resp_free(&r);
            return 1;
        }
    }

    /* Failure: redirected to /?failed=Reason+Words */
    if (errmsg) {
        if (r.final_url) {
            long f = str_find(r.final_url, "failed=", 0);
            if (f >= 0) {
                char* reason = url_decode(r.final_url + f + strlen("failed="));
                sbuf* b = sb_new();
                sb_printf(b, "%s", reason);
                free(reason);
                *errmsg = sb_take(b);
                http_resp_free(&r);
                return 0;
            }
        }
        {
            sbuf* b = sb_new();
            sb_printf(b, "Login failed (HTTP %ld).", r.status);
            *errmsg = sb_take(b);
        }
    }
    http_resp_free(&r);
    return 0;
}

int yacs_api_get(const char* base, const char* nick, const char* token,
                 const char* path_with_query, cJSON** out, char** errmsg)
{
    http_resp r;
    char* url;
    char* authh;
    sbuf* hdr;
    int ok = 0;

    *out = NULL;
    if (errmsg) *errmsg = NULL;
    url = join_url(base, path_with_query);
    authh = auth_header(nick, token);
    hdr = sb_new();
    sb_printf(hdr, "%sAccept: application/json\r\n", authh);
    free(authh);

    if (!http_request(url, "GET", hdr->p, NULL, 0, REST_TIMEOUT_MS, &r)) {
        sb_free(hdr);
        free(url);
        if (errmsg) *errmsg = xstrdup("Cannot reach server.");
        return 0;
    }
    sb_free(hdr);
    free(url);

    if (r.status == 401) {
        if (errmsg) *errmsg = xstrdup("Session expired.");
    } else if (r.status != 200 || !r.body) {
        if (errmsg) {
            sbuf* b = sb_new();
            sb_printf(b, "HTTP %ld from %s", r.status, path_with_query);
            *errmsg = sb_take(b);
        }
    } else {
        *out = cJSON_Parse(r.body);
        if (!*out) {
            if (errmsg) *errmsg = xstrdup("Bad JSON from server.");
        } else {
            ok = 1;
        }
    }
    http_resp_free(&r);
    return ok;
}

int yacs_get_me(const char* base, const char* nick, const char* token,
                cJSON** out, char** errmsg)
{
    return yacs_api_get(base, nick, token, "/api/me", out, errmsg);
}

int yacs_get_channels(const char* base, const char* nick, const char* token,
                      cJSON** out, char** errmsg)
{
    return yacs_api_get(base, nick, token, "/channels", out, errmsg);
}

int yacs_get_messages(const char* base, const char* nick, const char* token,
                      long channel_id, int count, int offset,
                      cJSON** out, char** errmsg)
{
    sbuf* p = sb_new();
    int ret;
    sb_printf(p, "/messages/%ld?count=%d&offset=%d",
              channel_id, count, offset);
    ret = yacs_api_get(base, nick, token, p->p, out, errmsg);
    sb_free(p);
    return ret;
}

int yacs_get_fellows(const char* base, const char* nick, const char* token,
                     cJSON** out, char** errmsg)
{
    return yacs_api_get(base, nick, token, "/fellows", out, errmsg);
}
