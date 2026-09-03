/* yacs-win32 -- room.c
 * Main chat window: channel list, fellows list, message view and the
 * composer. Talks to the server through yacsapi (REST) and sio
 * (Socket.IO polling).
 * Released under the MIT License.
 */
#include "gui.h"
#include "sio.h"
#include "util.h"
#include "yacsapi.h"

#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define IDC_CLIST     2001
#define IDC_FLIST     2002
#define IDC_MSG       2003
#define IDC_INPUT     2004
#define IDC_SEND      2005
#define IDC_REFRESH   2006
#define IDC_LOADMORE  2007
#define IDC_STATUSBAR 2008

#define FETCH_COUNT 50

#include <commctrl.h>


static HWND g_room = NULL;
static sio_client g_sio;
static cJSON* g_channels = NULL;   /* array from /channels */
static long g_channel = 0;         /* current channel id */
static int  g_loaded = 0;          /* messages currently shown */
static int  g_switching = 0;       /* guard against race on msg fetch */

HWND room_window(void)
{
    return g_room;
}

/* ---------------- helpers ---------------- */

static void status_text(const char* s)
{
    SendDlgItemMessageA(g_room, IDC_STATUSBAR, SB_SETTEXTA, 0, (LPARAM)s);
}

/* epoch milliseconds -> "HH:MM" (local time) */
static void fmt_time(double ms, char* out, size_t bs)
{
    time_t t = (time_t)(ms / 1000.0);
    struct tm* lt = localtime(&t);
    if (lt)
        snprintf(out, bs, "%02d:%02d", lt->tm_hour, lt->tm_min);
    else
        snprintf(out, bs, "??:??");
}

/* Decode the small set of HTML entities the server may include. */
static void decode_entities(const char* in, sbuf* out)
{
    const char* p = in;
    while (*p) {
        if (*p == '&') {
            if (strncmp(p, "&lt;", 4) == 0)      { sb_putc(out, '<');  p += 4; }
            else if (strncmp(p, "&gt;", 4) == 0) { sb_putc(out, '>');  p += 4; }
            else if (strncmp(p, "&quot;", 6) == 0){ sb_putc(out, '"'); p += 6; }
            else if (strncmp(p, "&#39;", 5) == 0){ sb_putc(out, '\''); p += 5; }
            else if (strncmp(p, "&nbsp;", 6) == 0){ sb_putc(out, ' '); p += 6; }
            else if (strncmp(p, "&amp;", 5) == 0){ sb_putc(out, '&');  p += 5; }
            else                                  { sb_putc(out, *p++); }
        } else {
            sb_putc(out, *p++);
        }
    }
}

/* Strip BBCode tags down to readable plain text for the M1 message view. */
static char* bbcode_to_text(const char* in)
{
    sbuf* mid = sb_new();
    sbuf* out;
    const char* p = in;
    while (*p) {
        if (*p == '[') {
            const char* e = strchr(p, ']');
            if (e && e - p < 64) {
                char tag[64];
                size_t tl = (size_t)(e - p - 1);
                memcpy(tag, p + 1, tl);
                tag[tl] = 0;
                _strlwr(tag);
                if (strcmp(tag, "br") == 0) {
                    sb_puts(mid, "\n");
                } else if (strcmp(tag, "quote") == 0) {
                    sb_puts(mid, "> ");
                } else if (strncmp(tag, "color", 5) == 0 ||
                           strncmp(tag, "ref", 3) == 0) {
                    /* attributes: drop */
                } else {
                    /* [b] [i] [u] [s] [code] and closing tags: drop */
                }
                p = e + 1;
                continue;
            }
        }
        sb_putc(mid, *p++);
    }
    out = sb_new();
    decode_entities(mid->p, out);
    sb_free(mid);
    return sb_take(out);
}

/* Append/prepend a line to the message edit control. */
static void msgedit_append(int at_end, const char* line)
{
    HWND e = GetDlgItem(g_room, IDC_MSG);
    size_t len = GetWindowTextLengthA(e);
    if (!at_end && len)
        SendMessageA(e, EM_SETSEL, 0, 0);
    else
        SendMessageA(e, EM_SETSEL, len, len);
    SendMessageA(e, EM_REPLACESEL, FALSE, (LPARAM)line);
}

/* Format one message JSON object into "[HH:MM] nick : body". */
static char* format_msg(const cJSON* msg)
{
    const cJSON* idj = cJSON_GetObjectItemCaseSensitive(msg, "id");
    const cJSON* au = cJSON_GetObjectItemCaseSensitive(msg, "author");
    const cJSON* dt = cJSON_GetObjectItemCaseSensitive(msg, "datetime");
    const cJSON* bo = cJSON_GetObjectItemCaseSensitive(msg, "body");
    char* body;
    char* esc;
    sbuf* line = sb_new();
    char tbuf[8];

    fmt_time(cJSON_IsNumber(dt) ? dt->valuedouble : 0, tbuf, sizeof(tbuf));
    body = bbcode_to_text(cJSON_IsString(bo) ? bo->valuestring : "");
    /* CR-safe for the EDIT control */
    esc = xmalloc(strlen(body) * 2 + 1);
    {
        const char* s = body;
        char* d = esc;
        for (; *s; s++) {
            if (*s == '\r')
                continue;
            if (*s == '\n') {
                *d++ = '\r';
                *d++ = '\n';
            } else {
                *d++ = *s;
            }
        }
        *d = 0;
    }
    free(body);

    sb_printf(line, "[%s] %s : %s\r\n",
              tbuf,
              cJSON_IsString(au) ? au->valuestring : "?",
              esc);
    free(esc);
    (void)idj;
    return sb_take(line);
}

/* ---------------- REST worker threads ---------------- */

static DWORD WINAPI channels_worker(LPVOID arg)
{
    cJSON* arr = NULL;
    char* err = NULL;
    (void)arg;
    if (yacs_get_channels(g_creds.server, g_creds.nick, g_creds.token,
                          &arr, &err))
        PostMessageA(g_room, WM_APP_CHANNELS, 0, (LPARAM)arr);
    else
        free(err);
    return 0;
}

typedef struct {
    long channel;
    int  offset;
} msgjob;

static DWORD WINAPI messages_worker(LPVOID arg)
{
    msgjob* job = (msgjob*)arg;
    cJSON* arr = NULL;
    char* err = NULL;
    if (yacs_get_messages(g_creds.server, g_creds.nick, g_creds.token,
                          job->channel, FETCH_COUNT, job->offset,
                          &arr, &err))
        PostMessageA(g_room, WM_APP_MSGS, (WPARAM)job->channel,
                     (LPARAM)arr);
    else
        free(err);
    free(job);
    return 0;
}

static DWORD WINAPI fellows_worker(LPVOID arg)
{
    cJSON* j = NULL;
    char* err = NULL;
    (void)arg;
    if (yacs_get_fellows(g_creds.server, g_creds.nick, g_creds.token,
                         &j, &err))
        PostMessageA(g_room, WM_APP_FELLOWS, 0, (LPARAM)j);
    else
        free(err);
    return 0;
}

static void kick_worker(LPTHREAD_START_ROUTINE fn, void* arg)
{
    HANDLE t = CreateThread(NULL, 0, fn, arg, 0, NULL);
    if (t)
        CloseHandle(t);
    else
        free(arg);
}

static void refresh_channels(void)
{
    kick_worker(channels_worker, NULL);
}

static void fetch_messages(long channel, int offset)
{
    msgjob* job = xmalloc(sizeof(msgjob));
    job->channel = channel;
    job->offset = offset;
    kick_worker(messages_worker, job);
}

static void refresh_fellows(void)
{
    kick_worker(fellows_worker, NULL);
}

/* ---------------- channel switching ---------------- */

static void sio_emit_json(sio_client* c, const char* ev, const char* args)
{
    sio_emit(c, ev, args);
}

static void switch_channel(long id, int rejoin)
{
    sbuf* args;
    char* en;
    char* et;

    g_channel = id;
    g_loaded = 0;
    g_switching = 1;
    SetDlgItemTextA(g_room, IDC_MSG, "");
    SetDlgItemTextA(g_room, IDC_FLIST, "");

    en = json_escape(g_creds.nick);
    et = json_escape(g_creds.token);
    args = sb_new();
    sb_printf(args, "{\"to\":%ld,\"nick\":\"%s\",\"token\":\"%s\",\"rejoin\":%s}",
              id, en, et, rejoin ? "true" : "false");
    free(en);
    free(et);
    sio_emit_json(&g_sio, "sw_channel", args->p);
    sb_free(args);

    fetch_messages(id, 0);
    refresh_fellows();
}

static void on_channels_loaded(cJSON* arr)
{
    HWND lb = GetDlgItem(g_room, IDC_CLIST);
    cJSON* c;
    int idx;
    int keep = -1;
    int first_id = 0;
    cJSON* old = g_channels;

    g_channels = arr;
    if (old)
        cJSON_Delete(old);

    SendMessageA(lb, LB_RESETCONTENT, 0, 0);
    idx = 0;
    cJSON_ArrayForEach(c, arr) {
        const cJSON* idj = cJSON_GetObjectItemCaseSensitive(c, "id");
        const cJSON* nmj = cJSON_GetObjectItemCaseSensitive(c, "name");
        const cJSON* adj = cJSON_GetObjectItemCaseSensitive(c, "is_admin");
        sbuf* b = sb_new();
        long id = cJSON_IsNumber(idj) ? (long)idj->valuedouble : 0;
        int isadm = cJSON_IsTrue(adj) ||
                    (cJSON_IsNumber(adj) && adj->valuedouble != 0);
        sb_printf(b, "[%ld] %s%s", id, isadm ? "*" : " ",
                  cJSON_IsString(nmj) ? nmj->valuestring : "?");
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)b->p);
        sb_free(b);
        if (!first_id)
            first_id = id;
        if (id == g_channel)
            keep = idx;
        idx++;
    }

    if (keep >= 0) {
        SendMessageA(lb, LB_SETCURSEL, keep, 0);
        /* keep current channel */
    } else {
        SendMessageA(lb, LB_SETCURSEL, 0, 0);
        if (first_id)
            switch_channel(first_id, 1);
        else {
            g_channel = 0;
            SetDlgItemTextA(g_room, IDC_MSG, "");
        }
    }
}

static void on_messages_loaded(long channel, cJSON* arr)
{
    /* messages arrive newest-first; render oldest-first */
    int n = cJSON_GetArraySize(arr);
    int i;
    sbuf* block = sb_new();
    cJSON* m;
    BOOL at_end;

    if (channel != g_channel) {
        cJSON_Delete(arr);
        return;
    }
    g_switching = 0;

    if (g_loaded == 0) {
        SetDlgItemTextA(g_room, IDC_MSG, "");
        at_end = TRUE;
    } else {
        at_end = FALSE; /* prepend older history at the top */
    }

    /* build one block for flicker-free insertion */
    for (i = n - 1; i >= 0; i--) {
        m = cJSON_GetArrayItem(arr, i);
        {
            char* line = format_msg(m);
            sb_puts(block, line);
            free(line);
        }
    }
    g_loaded += n;
    cJSON_Delete(arr);

    if (block->len)
        msgedit_append(at_end, block->p);
    sb_free(block);

    {
        char st[96];
        snprintf(st, sizeof(st), "%d message(s) loaded", g_loaded);
        status_text(st);
    }
}

/* ---------------- fellows ---------------- */

static void on_fellows_loaded(cJSON* j)
{
    const cJSON* fl = cJSON_GetObjectItemCaseSensitive(j, "fellows");
    const cJSON* f;
    sbuf* b = sb_new();

    if (cJSON_IsArray(fl)) {
        cJSON_ArrayForEach(f, fl) {
            if (cJSON_IsString(f))
                sb_printf(b, "%s\r\n", f->valuestring);
            else if (cJSON_IsObject(f)) {
                const cJSON* nj =
                    cJSON_GetObjectItemCaseSensitive(f, "nick");
                if (cJSON_IsString(nj))
                    sb_printf(b, "%s\r\n", nj->valuestring);
            }
        }
    }
    SetDlgItemTextA(g_room, IDC_FLIST, b->p);
    sb_free(b);
    cJSON_Delete(j);
}

static void fellow_join(const char* nick)
{
    HWND lb = GetDlgItem(g_room, IDC_FLIST);
    if (!nick || _stricmp(nick, g_creds.nick) == 0)
        return;
    if (SendMessageA(lb, LB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)nick) !=
        LB_ERR)
        return;
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)nick);
}

static void fellow_leave(const char* nick)
{
    HWND lb = GetDlgItem(g_room, IDC_FLIST);
    int idx;
    if (!nick)
        return;
    idx = (int)SendMessageA(lb, LB_FINDSTRINGEXACT, (WPARAM)-1,
                            (LPARAM)nick);
    if (idx != LB_ERR)
        SendMessageA(lb, LB_DELETESTRING, (WPARAM)idx, 0);
}

/* ---------------- socket events ---------------- */

static void on_sio_event(sio_event* e)
{
    if (strcmp(e->name, "msg_deliver") == 0) {
        if (cJSON_IsObject(e->data)) {
            char* line = format_msg(e->data);
            msgedit_append(TRUE, line);
            free(line);
            g_loaded++;
            {
                /* scroll to bottom */
                HWND me = GetDlgItem(g_room, IDC_MSG);
                SendMessageA(me, EM_SETSEL,
                             GetWindowTextLengthA(me),
                             GetWindowTextLengthA(me));
                SendMessageA(me, EM_SCROLLCARET, 0, 0);
            }
        }
    } else if (strcmp(e->name, "joining") == 0) {
        const cJSON* t = cJSON_GetObjectItemCaseSensitive(e->data, "target");
        if (cJSON_IsString(t))
            fellow_join(t->valuestring);
    } else if (strcmp(e->name, "leaving") == 0) {
        const cJSON* t = cJSON_GetObjectItemCaseSensitive(e->data, "target");
        if (cJSON_IsString(t))
            fellow_leave(t->valuestring);
    } else if (strcmp(e->name, "channel_updated") == 0) {
        refresh_channels();
    } else if (strcmp(e->name, "msg_delete") == 0) {
        /* M1: full reload is the simplest consistent reaction */
        if (g_channel)
            fetch_messages(g_channel, 0);
    } else if (strcmp(e->name, "kicked") == 0) {
        MessageBoxA(g_room, "You're kicked out :(", "Kicked",
                    MB_ICONEXCLAMATION);
        DestroyWindow(g_room);
    }
    sio_event_free(e);
}

/* ---------------- composer ---------------- */

static void send_current(void)
{
    char* body = GetDlgItemTextA_alloc(g_room, IDC_INPUT);
    sbuf* args;
    char* esc;
    char* en;
    char* et;

    if (!body[0]) {
        free(body);
        return;
    }
    esc = json_escape(body);
    en = json_escape(g_creds.nick);
    et = json_escape(g_creds.token);
    args = sb_new();
    sb_printf(args, "{\"author\":\"%s\",\"token\":\"%s\",\"body\":\"%s\",\"attachments\":[]}",
              en, et, esc);
    free(esc); free(en); free(et);
    sio_emit(&g_sio, "msg_send", args->p);
    sb_free(args);

    SetDlgItemTextA(g_room, IDC_INPUT, "");
    SetFocus(GetDlgItem(g_room, IDC_INPUT));
    free(body);
}

/* ---------------- window ---------------- */

#define PANEL_W 180

static void layout(HWND w)
{
    RECT rc;
    int cw, ch;
    GetClientRect(w, &rc);
    cw = rc.right - rc.left;
    ch = rc.bottom - rc.top;
    if (cw < 100 || ch < 100)
        return;

    /* status bar at the bottom */
    SendMessageA(GetDlgItem(w, IDC_STATUSBAR), WM_SIZE, 0, 0);

    /* left panel: channels + fellows */
    MoveWindow(GetDlgItem(w, IDC_CLIST), 4, 4, PANEL_W - 8,
               (ch - 8) / 2, TRUE);
    MoveWindow(GetDlgItem(w, IDC_FLIST), 4, ch / 2, PANEL_W - 8,
               (ch - 8) / 2, TRUE);

    /* right side */
    MoveWindow(GetDlgItem(w, IDC_REFRESH), PANEL_W, 4, 90, 24, TRUE);
    MoveWindow(GetDlgItem(w, IDC_LOADMORE), PANEL_W + 96, 4, 90, 24, TRUE);
    MoveWindow(GetDlgItem(w, IDC_MSG), PANEL_W, 32, cw - PANEL_W - 4,
               ch - 32 - 66, TRUE);
    MoveWindow(GetDlgItem(w, IDC_INPUT), PANEL_W, ch - 30, cw - PANEL_W - 90,
               24, TRUE);
    MoveWindow(GetDlgItem(w, IDC_SEND), cw - 86, ch - 30, 82, 24, TRUE);
}

static LRESULT CALLBACK room_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE: {
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HWND h;
        char title[80];
        g_room = w;

        h = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", NULL,
                            WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                            LBS_NOTIFY | LBS_HASSTRINGS,
                            0, 0, 0, 0, w, (HMENU)IDC_CLIST, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        h = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", NULL,
                            WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                            LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
                            0, 0, 0, 0, w, (HMENU)IDC_FLIST, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", NULL,
                            WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                            ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                            0, 0, 0, 0, w, (HMENU)IDC_MSG, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(h, EM_SETLIMITTEXT, 0x400000, 0);

        h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", NULL,
                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                            0, 0, 0, 0, w, (HMENU)IDC_INPUT, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(h, EM_SETLIMITTEXT, 4000, 0);

        h = CreateWindowExA(0, "BUTTON", "Send",
                            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                            0, 0, 0, 0, w, (HMENU)IDC_SEND, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        h = CreateWindowExA(0, "BUTTON", "Refresh",
                            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            0, 0, 0, 0, w, (HMENU)IDC_REFRESH, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        h = CreateWindowExA(0, "BUTTON", "Load more",
                            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            0, 0, 0, 0, w, (HMENU)IDC_LOADMORE, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        h = CreateWindowExA(0, STATUSCLASSNAMEA, NULL,
                            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                            0, 0, 0, 0, w, (HMENU)IDC_STATUSBAR, NULL, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

        snprintf(title, sizeof(title), "YACS - %s", g_creds.nick);
        SetWindowTextA(w, title);

        /* bring the socket.io client up; the rest happens on events */
        sio_start(&g_sio, g_creds.server, g_creds.nick, g_creds.token,
                  g_creds.timeout_ms / 2 > 1000 ? g_creds.timeout_ms / 2
                                                : 1000,
                  w, WM_APP_SIO_CONN, WM_APP_SIO_DISC, WM_APP_SIO_EV);
        return 0;
    }
    case WM_SIZE:
        layout(w);
        return 0;

    case WM_SETFOCUS:
        SetFocus(GetDlgItem(w, IDC_INPUT));
        return 0;

    case WM_APP_SIO_CONN:
        status_text("Connected");
        refresh_channels();
        return 0;

    case WM_APP_SIO_DISC:
        status_text("Disconnected; retrying...");
        return 0;

    case WM_APP_SIO_EV:
        on_sio_event((sio_event*)lp);
        return 0;

    case WM_APP_CHANNELS:
        on_channels_loaded((cJSON*)lp);
        return 0;

    case WM_APP_MSGS:
        on_messages_loaded((long)wp, (cJSON*)lp);
        return 0;

    case WM_APP_FELLOWS:
        on_fellows_loaded((cJSON*)lp);
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CLIST:
            if (HIWORD(wp) == LBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageA(w, IDC_CLIST,
                                                   LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && g_channels) {
                    cJSON* c = cJSON_GetArrayItem(g_channels, sel);
                    const cJSON* idj =
                        cJSON_GetObjectItemCaseSensitive(c, "id");
                    if (cJSON_IsNumber(idj) &&
                        (long)idj->valuedouble != g_channel)
                        switch_channel((long)idj->valuedouble, 0);
                }
            }
            break;
        case IDC_SEND:
            if (HIWORD(wp) == BN_CLICKED)
                send_current();
            break;
        case IDC_REFRESH:
            if (HIWORD(wp) == BN_CLICKED)
                refresh_channels();
            break;
        case IDC_LOADMORE:
            if (HIWORD(wp) == BN_CLICKED && g_channel)
                fetch_messages(g_channel, g_loaded);
            break;
        }
        return 0;

    case WM_DESTROY:
        g_room = NULL;
        sio_stop(&g_sio);
        if (g_channels) {
            cJSON_Delete(g_channels);
            g_channels = NULL;
        }
        /* return to the login screen */
        CreateWindowExA(0, "YACSLogin", "The YACS Client",
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                        WS_MINIMIZEBOX,
                        CW_USEDEFAULT, CW_USEDEFAULT, 400, 260,
                        NULL, NULL, GetModuleHandleA(NULL), NULL);
        return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

ATOM register_room_class(HINSTANCE hInst)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = room_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hIcon = LoadIconA(hInst, (LPCSTR)IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "YACSRoom";
    return RegisterClassA(&wc);
}

HWND create_room_window(HINSTANCE hInst)
{
    HWND w = CreateWindowExA(0, "YACSRoom", "YACS",
                             WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 760, 520,
                             NULL, NULL, hInst, NULL);
    if (w) {
        ShowWindow(w, SW_SHOW);
        UpdateWindow(w);
    }
    return w;
}
