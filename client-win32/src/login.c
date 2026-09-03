/* yacs-win32 -- login.c
 * Login window: server/nick/phrase + CAPTCHA, then hands the session
 * over to the room window.
 * Released under the MIT License.
 */
#include "gui.h"
#include "util.h"
#include "yacsapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IDC_SERVER    1001
#define IDC_NICK      1002
#define IDC_PHRASE    1003
#define IDC_NEWCAP    1004
#define IDC_CAPIMG    1005
#define IDC_LOGIN     1006
#define IDC_STATUS    1007
#define IDC_CODE      1104

static HWND g_login_wnd = NULL;

typedef struct {
    yacs_captcha cap;
    char identifier[64];
} login_state;

static login_state g_ls;

static void set_status(const char* text)
{
    HWND s = GetDlgItem(g_login_wnd, IDC_STATUS);
    SetWindowTextA(s, text ? text : "");
}

/* ---------------- worker threads ---------------- */

typedef struct {
    char server[512];
} fetchjob;

static DWORD WINAPI captcha_worker(LPVOID arg)
{
    fetchjob* job = (fetchjob*)arg;
    yacs_captcha cap;
    char* err = NULL;
    if (yacs_get_captcha(job->server, &cap, &err))
        PostMessageA(g_login_wnd, WM_APP_CAPTCHA, 1, (LPARAM)&cap);
    else
        PostMessageA(g_login_wnd, WM_APP_CAPTCHA, 0,
                     err ? (LPARAM)err : (LPARAM)xstrdup("Fetch failed."));
    free(job);
    return 0;
}

typedef struct {
    char server[512];
    char nick[32];
    char phrase[64];
    char captcha[16];
    char identifier[64];
} loginjob;

static DWORD WINAPI login_worker(LPVOID arg)
{
    loginjob* job = (loginjob*)arg;
    char* token = NULL;
    char* err = NULL;
    if (yacs_login(job->server, job->nick, job->phrase, job->captcha,
                   job->identifier, &token, &err)) {
        /* Verify the session and learn the role/timeout. */
        cJSON* me = NULL;
        char* merr = NULL;
        memset(&g_creds, 0, sizeof(g_creds));
        snprintf(g_creds.server, sizeof(g_creds.server), "%s", job->server);
        snprintf(g_creds.nick, sizeof(g_creds.nick), "%s", job->nick);
        snprintf(g_creds.token, sizeof(g_creds.token), "%s", token);
        g_creds.timeout_ms = 5000;
        g_creds.is_admin = 0;
        free(token);
        if (yacs_get_me(job->server, g_creds.nick, g_creds.token, &me,
                        &merr)) {
            cJSON* u = cJSON_GetObjectItemCaseSensitive(me, "user");
            cJSON* role;
            cJSON* to;
            if (!u)
                u = me;
            role = cJSON_GetObjectItemCaseSensitive(u, "role");
            to = cJSON_GetObjectItemCaseSensitive(u, "timeout");
            if (cJSON_IsString(role) && role->valuestring &&
                strcmp(role->valuestring, "admin") == 0)
                g_creds.is_admin = 1;
            if (cJSON_IsNumber(to) && to->valuedouble >= 1000)
                g_creds.timeout_ms = (long)to->valuedouble;
            cJSON_Delete(me);
        } else {
            free(merr); /* proceed anyway; the room will surface errors */
        }
        PostMessageA(g_login_wnd, WM_APP_LOGIN, 1, 0);
    } else {
        PostMessageA(g_login_wnd, WM_APP_LOGIN, 0,
                     err ? (LPARAM)err : (LPARAM)xstrdup("Login failed."));
    }
    free(job);
    return 0;
}

static void start_captcha_fetch(void)
{
    fetchjob* job = xmalloc(sizeof(fetchjob));
    char* sv = GetDlgItemTextA_alloc(g_login_wnd, IDC_SERVER);
    snprintf(job->server, sizeof(job->server), "%s", sv);
    free(sv);
    captcha_clear(GetDlgItem(g_login_wnd, IDC_CAPIMG));
    yacs_captcha_free(&g_ls.cap);
    memset(&g_ls, 0, sizeof(g_ls));
    set_status("Connecting...");
    {
        HANDLE t = CreateThread(NULL, 0, captcha_worker, job, 0, NULL);
        if (t)
            CloseHandle(t);
        else
            free(job);
    }
}

/* ---------------- window proc ---------------- */

static void enable_controls(HWND w, BOOL en)
{
    EnableWindow(GetDlgItem(w, IDC_SERVER), en);
    EnableWindow(GetDlgItem(w, IDC_NICK), en);
    EnableWindow(GetDlgItem(w, IDC_PHRASE), en);
    EnableWindow(GetDlgItem(w, IDC_CODE), en);
    EnableWindow(GetDlgItem(w, IDC_NEWCAP), en);
    EnableWindow(GetDlgItem(w, IDC_LOGIN), en);
}

static void create_login_controls(HWND w)
{
    HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HWND h;

    CreateWindowExA(0, "STATIC", "&Server:",
                    WS_CHILD | WS_VISIBLE, 12, 14, 62, 20, w,
                    (HMENU)0, NULL, NULL);
    h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "http://localhost:8080",
                        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                        82, 12, 280, 22, w, (HMENU)IDC_SERVER, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

    CreateWindowExA(0, "STATIC", "&Nick:",
                    WS_CHILD | WS_VISIBLE, 12, 44, 62, 20, w,
                    (HMENU)0, NULL, NULL);
    h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                        82, 42, 280, 22, w, (HMENU)IDC_NICK, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
    SendMessageA(h, EM_SETLIMITTEXT, 31, 0);

    CreateWindowExA(0, "STATIC", "&Passphrase:",
                    WS_CHILD | WS_VISIBLE, 12, 74, 62, 20, w,
                    (HMENU)0, NULL, NULL);
    h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                        82, 72, 280, 22, w, (HMENU)IDC_PHRASE, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
    SendMessageA(h, EM_SETPASSWORDCHAR, (WPARAM)'*', 0);
    SendMessageA(h, EM_SETLIMITTEXT, 63, 0);

    CreateWindowExA(WS_EX_CLIENTEDGE, "YACSCaptchaView", NULL,
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                    82, 102, 150, 48, w, (HMENU)IDC_CAPIMG, NULL, NULL);
    h = CreateWindowExA(0, "BUTTON", "New image",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                        242, 112, 120, 26, w, (HMENU)IDC_NEWCAP, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

    CreateWindowExA(0, "STATIC", "&Code:",
                    WS_CHILD | WS_VISIBLE, 12, 162, 62, 20, w,
                    (HMENU)0, NULL, NULL);
    h = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                        82, 160, 120, 22, w, (HMENU)IDC_CODE, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
    SendMessageA(h, EM_SETLIMITTEXT, 15, 0);

    h = CreateWindowExA(0, "BUTTON", "Log in",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                        BS_DEFPUSHBUTTON,
                        242, 156, 120, 28, w, (HMENU)IDC_LOGIN, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);

    h = CreateWindowExA(0, "STATIC", "Fetching CAPTCHA...",
                        WS_CHILD | WS_VISIBLE, 12, 194, 350, 40, w,
                        (HMENU)IDC_STATUS, NULL, NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)f, 0);
}

static LRESULT CALLBACK login_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_login_wnd = w;
        memset(&g_ls, 0, sizeof(g_ls));
        create_login_controls(w);
        SetFocus(GetDlgItem(w, IDC_NICK));
        PostMessageA(w, WM_APP_CAPTCHA_FETCH, 0, 0);
        return 0;

    case WM_APP_CAPTCHA_FETCH:
        start_captcha_fetch();
        return 0;

    case WM_APP_CAPTCHA:
        if (wp) {
            yacs_captcha* cap = (yacs_captcha*)lp;
            g_ls.cap = *cap; /* take ownership */
            captcha_set_image(GetDlgItem(w, IDC_CAPIMG),
                              cap->png, cap->png_len);
            set_status("Enter the code and log in.");
        } else {
            char* err = (char*)lp;
            set_status(err);
            free(err);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_NEWCAP:
            if (HIWORD(wp) == BN_CLICKED)
                PostMessageA(w, WM_APP_CAPTCHA_FETCH, 0, 0);
            break;
        case IDC_LOGIN:
            if (HIWORD(wp) == BN_CLICKED) {
                char *server, *nick, *phrase, *code;
                loginjob* job;
                if (!g_ls.cap.identifier) {
                    set_status("CAPTCHA not loaded yet.");
                    return 0;
                }
                server = GetDlgItemTextA_alloc(w, IDC_SERVER);
                nick = GetDlgItemTextA_alloc(w, IDC_NICK);
                phrase = GetDlgItemTextA_alloc(w, IDC_PHRASE);
                code = GetDlgItemTextA_alloc(w, IDC_CODE);
                if (!server[0] || !nick[0] || !phrase[0] || !code[0]) {
                    set_status("All fields are required.");
                    free(server); free(nick); free(phrase); free(code);
                    return 0;
                }
                job = xmalloc(sizeof(loginjob));
                snprintf(job->server, sizeof(job->server), "%s", server);
                snprintf(job->nick, sizeof(job->nick), "%s", nick);
                snprintf(job->phrase, sizeof(job->phrase), "%s", phrase);
                snprintf(job->captcha, sizeof(job->captcha), "%s", code);
                snprintf(job->identifier, sizeof(job->identifier), "%s",
                         g_ls.cap.identifier);
                free(server); free(nick); free(phrase); free(code);
                enable_controls(w, FALSE);
                set_status("Logging in...");
                {
                    HANDLE t = CreateThread(NULL, 0, login_worker, job,
                                            0, NULL);
                    if (t)
                        CloseHandle(t);
                    else
                        free(job);
                }
            }
            break;
        }
        return 0;

    case WM_APP_LOGIN:
        enable_controls(w, TRUE);
        if (wp) {
            create_room_window(GetModuleHandleA(NULL));
            DestroyWindow(w);
        } else {
            char* err = (char*)lp;
            set_status(err);
            free(err);
            PostMessageA(w, WM_APP_CAPTCHA_FETCH, 0, 0); /* fresh CAPTCHA */
        }
        return 0;

    case WM_DESTROY:
        yacs_captcha_free(&g_ls.cap);
        g_login_wnd = NULL;
        if (!room_window())
            PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

ATOM register_login_class(HINSTANCE hInst)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = login_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hIcon = LoadIconA(hInst, (LPCSTR)IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "YACSLogin";
    return RegisterClassA(&wc);
}

HWND login_window(void)
{
    return g_login_wnd;
}
