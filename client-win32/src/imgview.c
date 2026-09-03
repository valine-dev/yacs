/* yacs-win32 -- imgview.c
 * CAPTCHA picture child window: decodes PNG with stb_image and blits
 * with GDI StretchDIBits (no GDI+, no COM -- safe for Windows 2000/XP).
 * Released under the MIT License.
 */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#include "gui.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char* px; /* RGBA, top-down */
    int w, h;
} capimg;

static void capimg_free(capimg* im)
{
    if (im) {
        free(im->px);
        free(im);
    }
}

static LRESULT CALLBACK captcha_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    capimg* im = (capimg*)GetWindowLongPtrW(w, GWLP_USERDATA);
    switch (m) {
    case WM_CREATE:
        SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        return 0;
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wp;
        RECT rc;
        HBRUSH br;
        GetClientRect(w, &rc);
        br = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        if (im && im->px) {
            RECT rc;
            BITMAPINFO bi;
            int cw, ch;
            GetClientRect(w, &rc);
            cw = rc.right - rc.left;
            ch = rc.bottom - rc.top;
            memset(&bi, 0, sizeof(bi));
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = im->w;
            bi.bmiHeader.biHeight = -im->h; /* top-down */
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, COLORONCOLOR);
            StretchDIBits(dc, 0, 0, cw, ch, 0, 0, im->w, im->h,
                          im->px, &bi, DIB_RGB_COLORS, SRCCOPY);
        } else {
            TextOutA(dc, 4, 4, "CAPTCHA unavailable", 19);
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_DESTROY:
        capimg_free(im);
        SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

ATOM register_captcha_class(HINSTANCE hInst)
{
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = captcha_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"YACSCaptchaView";
    return RegisterClassW(&wc);
}

void captcha_set_image(HWND h, const unsigned char* png, size_t len)
{
    int iw, ih, comp;
    unsigned char* rgba;
    capimg* im;

    rgba = stbi_load_from_memory(png, (int)len, &iw, &ih, &comp, 4);
    if (!rgba) {
        captcha_clear(h);
        return;
    }
    im = xmalloc(sizeof(capimg));
    im->px = rgba;
    im->w = iw;
    im->h = ih;
    capimg_free((capimg*)SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)im));
    InvalidateRect(h, NULL, TRUE);
}

void captcha_clear(HWND h)
{
    capimg_free((capimg*)SetWindowLongPtrW(h, GWLP_USERDATA, 0));
    InvalidateRect(h, NULL, TRUE);
}
