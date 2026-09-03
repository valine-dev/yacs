/* yacs-win32 -- sio.c
 * Minimal Socket.IO v4 client over Engine.IO v4 polling.
 * Released under the MIT License.
 */
#include "sio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "util.h"

static long long now_ms(void)
{
    /* GetTickCount: available since forever (XP-safe), 49-day wrap is
     * irrelevant for heartbeat timing. */
    return (long long)GetTickCount();
}

void sio_event_free(sio_event* e)
{
    if (!e)
        return;
    free(e->name);
    if (e->data)
        cJSON_Delete(e->data);
    free(e);
}

/* ---------------- queue ---------------- */

static void q_push(sio_client* c, char* pkt)
{
    EnterCriticalSection(&c->cs);
    if (c->qn == c->qcap) {
        c->qcap = c->qcap ? c->qcap * 2 : 8;
        c->q = xrealloc(c->q, (size_t)c->qcap * sizeof(char*));
    }
    c->q[c->qn++] = pkt;
    LeaveCriticalSection(&c->cs);
    SetEvent(c->h_post_wake);
}

/* Move the queue into *out (heap array of heap strings); returns count. */
static int q_drain(sio_client* c, char*** out)
{
    int n = 0;
    EnterCriticalSection(&c->cs);
    n = c->qn;
    *out = c->q;
    c->q = NULL;
    c->qn = 0;
    c->qcap = 0;
    LeaveCriticalSection(&c->cs);
    return n;
}

/* ---------------- packets ---------------- */

static void build_url(sio_client* c, char* buf, size_t bs)
{
    if (c->sid[0])
        snprintf(buf, bs, "%s/socket.io/?EIO=4&transport=polling&t=%lu&sid=%s",
                 c->base, (unsigned long)GetTickCount(), c->sid);
    else
        snprintf(buf, bs, "%s/socket.io/?EIO=4&transport=polling&t=%lu",
                 c->base, (unsigned long)GetTickCount());
}

/* auth JSON object: {"nick":"..","token":".."} */
static char* make_auth_json(sio_client* c)
{
    char* en = json_escape(c->nick);
    char* et = json_escape(c->token);
    sbuf* b = sb_new();
    sb_printf(b, "{\"nick\":\"%s\",\"token\":\"%s\"}", en, et);
    free(en);
    free(et);
    return sb_take(b);
}

static void post_pkt(sio_client* c, const char* pkt)
{
    http_resp r;
    char url[1024];
    build_url(c, url, sizeof(url));
    http_request(url, "POST", "Content-Type: text/plain;charset=UTF-8\r\n",
                 pkt, strlen(pkt), 20000, &r);
    http_resp_free(&r);
}

/* Handle one engine.io/socket.io packet (NUL-terminated string). */
static void handle_packet(sio_client* c, char* pkt)
{
    if (pkt[0] == '2') {
        /* engine.io ping -> pong (goes out with top priority) */
        q_push(c, xstrdup("3"));
    } else if (pkt[0] == '1') {
        /* engine.io close */
        InterlockedExchange(&c->reset, 1);
    } else if (pkt[0] == '4') {
        char t = pkt[1];
        if (t == '0') {
            /* namespace connect ack */
            InterlockedExchange(&c->state, SIO_CONNECTED);
            if (c->hwnd)
                PostMessageA(c->hwnd, c->msg_connected, 0, 0);
        } else if (t == '1') {
            /* namespace disconnect */
            InterlockedExchange(&c->reset, 1);
        } else if (t == '4') {
            /* connect_error */
            InterlockedExchange(&c->reset, 1);
            if (c->hwnd)
                PostMessageA(c->hwnd, c->msg_disconnected, 0, 0);
        } else if (t == '2') {
            /* Socket.IO event: 42["name",payload] */
            cJSON* arr = cJSON_Parse(pkt + 2);
            if (arr && cJSON_IsArray(arr) && cJSON_GetArraySize(arr) >= 2) {
                cJSON* namej = cJSON_GetArrayItem(arr, 0);
                if (cJSON_IsString(namej) && c->hwnd) {
                    sio_event* e = xmalloc(sizeof(sio_event));
                    e->name = xstrdup(namej->valuestring);
                    /* detach the payload so it survives deleting arr */
                    e->data = cJSON_DetachItemFromArray(arr, 1);
                    PostMessageA(c->hwnd, c->msg_event, 0, (LPARAM)e);
                }
            }
            if (arr)
                cJSON_Delete(arr);
        }
        /* t == '3': ack, ignored in M1 */
    }
    /* pkt[0] == '0': open packet (handshake only), handled by caller */
}

static void process_body(sio_client* c, char* body)
{
    char* p = body;
    while (p && *p) {
        char* next = strchr(p, '\x1e');
        if (next)
            *next = 0;
        handle_packet(c, p);
        p = next ? next + 1 : NULL;
    }
}

/* ---------------- worker threads ---------------- */

static DWORD WINAPI get_thread(LPVOID arg)
{
    sio_client* c = (sio_client*)arg;

    while (c->running) {
        http_resp r;
        char url[1024];
        int handshook = 0;

        InterlockedExchange(&c->state, SIO_CONNECTING);
        c->sid[0] = 0;
        InterlockedExchange(&c->reset, 0);

        /* --- handshake: GET until we receive the open packet --- */
        while (c->running && !handshook) {
            build_url(c, url, sizeof(url));
            if (!http_request(url, "GET", NULL, NULL, 0, 20000, &r)) {
                if (c->hwnd)
                    PostMessageA(c->hwnd, c->msg_disconnected, 0, 0);
                Sleep(3000);
                continue;
            }
            if (r.status == 200 && r.body && r.body[0] == '0') {
                cJSON* j = cJSON_Parse(r.body + 1);
                if (j) {
                    cJSON* sidj =
                        cJSON_GetObjectItemCaseSensitive(j, "sid");
                    if (cJSON_IsString(sidj) && sidj->valuestring)
                        snprintf(c->sid, sizeof(c->sid), "%s",
                                 sidj->valuestring);
                    cJSON_Delete(j);
                    handshook = 1;
                }
            }
            http_resp_free(&r);
            if (!handshook) {
                if (c->hwnd)
                    PostMessageA(c->hwnd, c->msg_disconnected, 0, 0);
                Sleep(3000);
            }
        }
        if (!c->running)
            break;

        /* --- namespace connect --- */
        {
            char* auth = make_auth_json(c);
            sbuf* b = sb_new();
            sb_printf(b, "40%s", auth);
            free(auth);
            post_pkt(c, b->p);
            free(sb_take(b));
        }

        /* --- long-poll loop --- */
        while (c->running && !c->reset) {
            build_url(c, url, sizeof(url));
            if (!http_request(url, "GET", NULL, NULL, 0, 40000, &r))
                break;
            if (r.status == 200 && r.body)
                process_body(c, r.body);
            http_resp_free(&r);
        }

        if (!c->running)
            break;

        if (InterlockedCompareExchange(&c->state, SIO_DISCONNECTED,
                                       SIO_CONNECTED) == SIO_CONNECTED) {
            if (c->hwnd)
                PostMessageA(c->hwnd, c->msg_disconnected, 0, 0);
        }
        InterlockedExchange(&c->state, SIO_DISCONNECTED);
        Sleep(2000);
    }
    return 0;
}

static DWORD WINAPI post_thread(LPVOID arg)
{
    sio_client* c = (sio_client*)arg;
    long long last_hb = now_ms();

    while (c->running) {
        long long t = now_ms();
        long long due = last_hb + c->hb_interval;
        DWORD wait = due > t ? (DWORD)(due - t) : 1;

        WaitForSingleObject(c->h_post_wake, wait);
        if (!c->running)
            break;

        /* application heartbeat keeps the YACS session alive */
        t = now_ms();
        if (InterlockedCompareExchange(&c->state, SIO_CONNECTED,
                                       SIO_CONNECTED) == SIO_CONNECTED &&
            t - last_hb >= c->hb_interval) {
            char* auth = make_auth_json(c);
            sbuf* b = sb_new();
            sb_printf(b, "42[\"heartbeat\",%s]", auth);
            free(auth);
            q_push(c, sb_take(b));
            last_hb = t;
        }

        /* flush pending packets */
        {
            char** pkts = NULL;
            int n = q_drain(c, &pkts);
            int i;
            for (i = 0; i < n; i++) {
                if (c->running)
                    post_pkt(c, pkts[i]);
                free(pkts[i]);
            }
            free(pkts);
        }
    }
    return 0;
}

/* ---------------- public API ---------------- */

void sio_emit(sio_client* c, const char* event, const char* json_args)
{
    sbuf* b;
    char* e;
    if (!c->running)
        return;
    e = json_escape(event);
    b = sb_new();
    sb_printf(b, "42[\"%s\"", e);
    free(e);
    if (json_args && *json_args) {
        sb_putc(b, ',');
        sb_puts(b, json_args);
    }
    sb_puts(b, "]");
    q_push(c, sb_take(b));
}

int sio_start(sio_client* c, const char* base, const char* nick,
              const char* token, long hb_interval_ms, HWND hwnd,
              UINT msg_connected, UINT msg_disconnected, UINT msg_event)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->base, sizeof(c->base), "%s", base);
    snprintf(c->nick, sizeof(c->nick), "%s", nick);
    snprintf(c->token, sizeof(c->token), "%s", token);
    c->hb_interval = hb_interval_ms > 0 ? hb_interval_ms : 1500;
    c->hwnd = hwnd;
    c->msg_connected = msg_connected;
    c->msg_disconnected = msg_disconnected;
    c->msg_event = msg_event;
    c->running = 1;
    c->state = SIO_DISCONNECTED;
    InitializeCriticalSection(&c->cs);
    c->h_post_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!c->h_post_wake)
        return 0;
    c->h_thread_get = CreateThread(NULL, 0, get_thread, c, 0, NULL);
    c->h_thread_post = CreateThread(NULL, 0, post_thread, c, 0, NULL);
    if (!c->h_thread_get || !c->h_thread_post) {
        sio_stop(c);
        return 0;
    }
    return 1;
}

void sio_stop(sio_client* c)
{
    int i;
    if (!c->running)
        return;
    c->running = 0;
    if (c->h_post_wake)
        SetEvent(c->h_post_wake);
    http_abort(); /* unblocks in-flight WinInet calls */
    if (c->h_thread_get)
        WaitForSingleObject(c->h_thread_get, 5000);
    if (c->h_thread_post)
        WaitForSingleObject(c->h_thread_post, 5000);
    if (c->h_thread_get)
        CloseHandle(c->h_thread_get);
    if (c->h_thread_post)
        CloseHandle(c->h_thread_post);
    if (c->h_post_wake)
        CloseHandle(c->h_post_wake);
    for (i = 0; i < c->qn; i++)
        free(c->q[i]);
    free(c->q);
    DeleteCriticalSection(&c->cs);
    memset(c, 0, sizeof(*c));
}
