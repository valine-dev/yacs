/* yacs-win32 -- main.c
 * Entry point and message loop.
 * Released under the MIT License.
 */
#include "gui.h"
#include "util.h"

#include <commctrl.h>

#include <stdio.h>
#include <stdlib.h>

creds_t g_creds;

int gui_run(HINSTANCE hInst, int nCmdShow)
{
    MSG msg;
    HWND login;

    InitCommonControls();

    if (!register_captcha_class(hInst) ||
        !register_login_class(hInst) ||
        !register_room_class(hInst))
        return 1;

    login = CreateWindowExA(0, "YACSLogin", "The YACS Client",
                            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                            WS_MINIMIZEBOX,
                            CW_USEDEFAULT, CW_USEDEFAULT, 400, 260,
                            NULL, NULL, hInst, NULL);
    if (!login)
        return 1;
    ShowWindow(login, nCmdShow ? nCmdShow : SW_SHOW);
    UpdateWindow(login);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        /* Let Tab navigate the login dialog without a dialog template. */
        if (!(msg.message == WM_KEYDOWN && msg.wParam == VK_TAB &&
              IsDialogMessageA(msg.hwnd, &msg))) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    return (int)msg.wParam;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmd, int nShow)
{
    (void)hPrev;
    (void)cmd;
    return gui_run(hInst, nShow);
}
