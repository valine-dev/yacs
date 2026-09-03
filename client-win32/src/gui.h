/* yacs-win32 -- gui.h
 * Shared UI declarations.
 * Released under the MIT License.
 */
#ifndef YACS_GUI_H
#define YACS_GUI_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* App-level WM_APP notifications (login window / worker threads). */
#define WM_APP_CAPTCHA       (WM_APP + 1)  /* wParam: ok; lParam: yacs_captcha* (ok) or char* errmsg (fail) */
#define WM_APP_LOGIN         (WM_APP + 2)  /* wParam: ok; lParam: 0 (ok) or char* errmsg (fail) */
#define WM_APP_CAPTCHA_FETCH (WM_APP + 4)  /* kick a CAPTCHA re-fetch */

/* Room window notifications from sio + workers. */
#define WM_APP_SIO_CONN  (WM_APP + 10)
#define WM_APP_SIO_DISC  (WM_APP + 11)
#define WM_APP_SIO_EV    (WM_APP + 12)  /* lParam: sio_event* */
#define WM_APP_CHANNELS  (WM_APP + 13)  /* lParam: cJSON* array */
#define WM_APP_MSGS      (WM_APP + 14)  /* wParam: chan; lParam: cJSON* array */
#define WM_APP_FELLOWS   (WM_APP + 15)  /* lParam: cJSON* {fellows:[..]} */

typedef struct {
    char server[512];
    char nick[32];
    char token[64];
    long timeout_ms;
    int  is_admin;
} creds_t;

extern creds_t g_creds;

/* gui_common.c */
ATOM register_login_class(HINSTANCE hInst);
ATOM register_room_class(HINSTANCE hInst);
HWND  login_window(void);
int   gui_run(HINSTANCE hInst, int nCmdShow);

/* imgview.c: CAPTCHA picture child window */
ATOM register_captcha_class(HINSTANCE hInst);
void  captcha_set_image(HWND h, const unsigned char* png, size_t len);
void  captcha_clear(HWND h);

/* room.c */
HWND create_room_window(HINSTANCE hInst);
HWND room_window(void);

#endif
