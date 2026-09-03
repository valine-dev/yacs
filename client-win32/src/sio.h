/* yacs-win32 -- sio.h
 * Minimal Socket.IO v4 client over the Engine.IO v4 *polling* transport.
 * Polling is plain HTTP GET/POST, so it works all the way back to
 * Windows 2000/XP where no WebSocket API exists.
 *
 * Protocol recap (EIO=4):
 *   GET  /socket.io/?EIO=4&transport=polling&t=<rand>
 *        -> "0{...sid, pingInterval, pingTimeout...}"
 *   POST body "40{...auth...}"          (Socket.IO namespace CONNECT)
 *   GET  long-poll with &sid=...
 *        -> packets separated by 0x1E, e.g.:
 *           "40{...}"        namespace connect ack
 *           "2"              engine.io ping  -> we must POST "3"
 *           "42[\"evt\",d]"  Socket.IO event
 *   POST body emits: "42[\"msg_send\",{...}]"
 *
 * Two worker threads: one long-polling GET loop, one POST pump that
 * also emits the application heartbeat.
 * Released under the MIT License.
 */
#ifndef YACS_SIO_H
#define YACS_SIO_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "cJSON.h"

enum {
    SIO_DISCONNECTED = 0,
    SIO_CONNECTING   = 1,
    SIO_CONNECTED    = 2
};

typedef struct {
    char* name;   /* event name, heap */
    cJSON* data;  /* event payload (2nd array element), caller frees */
} sio_event;

typedef struct {
    char  base[512];
    char  nick[32];
    char  token[64];
    long  hb_interval;    /* heartbeat interval, ms */
    HWND  hwnd;
    UINT  msg_connected;
    UINT  msg_disconnected;
    UINT  msg_event;

    volatile LONG running;
    volatile LONG state;
    volatile LONG reset;  /* set when the transport must be re-established */

    CRITICAL_SECTION cs;
    HANDLE h_post_wake;   /* auto-reset; kicks the POST pump */
    char** q;
    int    qn, qcap;
    char   sid[128];
    HANDLE h_thread_get;
    HANDLE h_thread_post;
} sio_client;

/*
 * Start the client. Messages posted to hwnd:
 *   msg_connected / msg_disconnected : wParam=0, lParam=0
 *   msg_event : lParam = (sio_event*) heap; UI frees via sio_event_free()
 */
int sio_start(sio_client* c, const char* base, const char* nick,
              const char* token, long hb_interval_ms, HWND hwnd,
              UINT msg_connected, UINT msg_disconnected, UINT msg_event);

/* Queue a Socket.IO event emit. json_args may be NULL. */
void sio_emit(sio_client* c, const char* event, const char* json_args);

void sio_stop(sio_client* c);

void sio_event_free(sio_event* e);

#endif
