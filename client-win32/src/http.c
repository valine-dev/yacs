/* yacs-win32 -- http.c
 * Minimal WinInet wrapper.
 * Released under the MIT License.
 */
#include "http.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wininet.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/* Shared InternetOpen handle, created lazily. Closing it from another
 * thread (http_abort) is the documented way to unblock in-flight
 * synchronous requests. */
static CRITICAL_SECTION g_cs;
static LONG             g_cs_init = 0;
static HINTERNET        g_hOpen = NULL;

static CRITICAL_SECTION* http_cs(void)
{
    if (InterlockedCompareExchange(&g_cs_init, 1, 0) == 0) {
        InitializeCriticalSection(&g_cs);
        InterlockedExchange(&g_cs_init, 2);
    }
    /* Spin briefly if another thread is initializing. */
    while (g_cs_init != 2)
        Sleep(0);
    return &g_cs;
}

static HINTERNET http_open(void)
{
    HINTERNET h;
    EnterCriticalSection(http_cs());
    h = g_hOpen;
    if (!h) {
        h = InternetOpenA("yacs-win32/0.1",
                          INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
        if (h)
            g_hOpen = h;
    }
    LeaveCriticalSection(http_cs());
    return h;
}

void http_abort(void)
{
    HINTERNET h;
    EnterCriticalSection(http_cs());
    h = g_hOpen;
    g_hOpen = NULL;
    LeaveCriticalSection(http_cs());
    if (h)
        InternetCloseHandle(h);
}

void http_resp_free(http_resp* r)
{
    if (!r)
        return;
    free(r->body);
    free(r->final_url);
    memset(r, 0, sizeof(*r));
}

int http_request(const char* url, const char* method,
                 const char* extra_headers,
                 const char* body, size_t body_len,
                 long recv_timeout_ms, http_resp* out)
{
    URL_COMPONENTSA uc;
    char  scheme[16], host[256], path[1024], extra[512];
    char  hdr[2048];
    DWORD sec_opts;
    BOOL  secure, ok;
    HINTERNET hOpen, hConn, hReq = NULL;
    sbuf* rb;
    http_resp r;

    memset(&r, 0, sizeof(r));
    if (!out)
        return 0;
    *out = r;
    if (!url || !method)
        return 0;

    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszScheme = scheme;     uc.dwSchemeLength = sizeof(scheme);
    uc.lpszHostName = host;     uc.dwHostNameLength = sizeof(host);
    uc.lpszUrlPath = path;      uc.dwUrlPathLength = sizeof(path);
    uc.lpszExtraInfo = extra;   uc.dwExtraInfoLength = sizeof(extra);
    if (!InternetCrackUrlA(url, 0, 0, &uc))
        return 0;

    secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);

    hOpen = http_open();
    if (!hOpen)
        return 0;

    hConn = InternetConnectA(hOpen, host, uc.nPort, NULL, NULL,
                             INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConn)
        return 0;

    {
        char openpath[1536];
        snprintf(openpath, sizeof(openpath), "%s%s", path, extra);
        hReq = HttpOpenRequestA(hConn, method, openpath, "HTTP/1.1", NULL, NULL,
                                INTERNET_FLAG_RELOAD |
                                INTERNET_FLAG_NO_CACHE_WRITE |
                                INTERNET_FLAG_NO_UI |
                                INTERNET_FLAG_NO_COOKIES |
                                INTERNET_FLAG_KEEP_CONNECTION |
                                (secure ? INTERNET_FLAG_SECURE : 0), 0);
    }
    if (!hReq)
        goto fail;

#define SET_TO(opt, val) do { \
        DWORD _v = (DWORD)(val); \
        InternetSetOptionA(hReq, (opt), &_v, sizeof(_v)); \
    } while (0)
    SET_TO(INTERNET_OPTION_CONNECT_TIMEOUT, 15000);
    SET_TO(INTERNET_OPTION_SEND_TIMEOUT, 15000);
    SET_TO(INTERNET_OPTION_RECEIVE_TIMEOUT,
           recv_timeout_ms > 0 ? recv_timeout_ms : 40000);
#undef SET_TO

    if (secure) {
        /* Accept whatever the old SChannel can negotiate; self-hosted
         * servers are the primary target anyway. */
        sec_opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                   SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                   SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        InternetSetOptionA(hReq, INTERNET_OPTION_SECURITY_FLAGS,
                           &sec_opts, sizeof(sec_opts));
    }

    snprintf(hdr, sizeof(hdr), "User-Agent: yacs-win32/0.1\r\n%s",
             extra_headers ? extra_headers : "");
    if (!HttpAddRequestHeadersA(hReq, hdr, (DWORD)-1, HTTP_ADDREQ_FLAG_ADD))
        goto fail;

    ok = HttpSendRequestA(hReq, NULL, 0, (LPVOID)body,
                          body ? (DWORD)body_len : 0);
    if (!ok)
        goto fail;

    {
        DWORD sc = 0, dw = sizeof(sc);
        if (!HttpQueryInfoA(hReq,
                            HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
                            &sc, &dw, NULL))
            goto fail;
        r.status = (long)sc;
    }

    {
        char furl[2048];
        DWORD bl = sizeof(furl);
        if (InternetQueryOptionA(hReq, INTERNET_OPTION_URL, furl, &bl))
            r.final_url = xstrdup(furl);
    }

    rb = sb_new();
    for (;;) {
        char tmp[8192];
        DWORD rd = 0;
        if (!InternetReadFile(hReq, tmp, sizeof(tmp), &rd))
            break;
        if (rd == 0)
            break;
        sb_putn(rb, tmp, rd);
    }
    r.body_len = rb->len;
    r.body = sb_take(rb);

    InternetCloseHandle(hReq);
    InternetCloseHandle(hConn);
    *out = r;
    return 1;

fail:
    if (hReq)
        InternetCloseHandle(hReq);
    InternetCloseHandle(hConn);
    http_resp_free(&r);
    return 0;
}
