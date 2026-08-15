# Bot API Reference

This document is the complete reference for writing bots on YACS. For a
server-operator-oriented introduction (how to enable the bot, assign the API
key and grant admin rights), see the *Bot Access* section of the
[README](../README.md).

## Architecture Overview

YACS bots speak the **exact same protocol as the browser client**. The only
bot-specific endpoint is `/bot/auth`, which exchanges the server-assigned API
key for a regular session:

```
POST /bot/auth  ──►  { nick, token, is_admin, timeout }
                           │
          ┌────────────────┴─────────────────┐
          ▼                                  ▼
   REST APIs                        Socket.IO realtime
   (HTTP Basic Auth)                (auth = {nick, token})
```

There is no persistent bot account: a bot session lives in memory like any
human session, and is reclaimed by the garbage collector if it stops
heartbeating. Re-authenticating is cheap and always possible.

## Authentication

### `POST /bot/auth`

Exchanges the API key for a session. This is the only endpoint that accepts
the API key — everything else uses the returned token.

**Request body** (JSON, `Content-Type: application/json` required):

```json
{ "apikey": "the-key-from-config-toml" }
```

**Response `200 OK`**:

```json
{
  "nick": "YACS_Bot",
  "token": "2b140ad7-7b49-46ed-8f0c-5e58a45bac9d",
  "is_admin": true,
  "timeout": 5000
}
```

| Field      | Meaning                                                        |
|------------|----------------------------------------------------------------|
| `nick`     | The reserved bot name from `[bot].name`.                       |
| `token`    | Session token. Treat it as a password.                         |
| `is_admin` | Whether this session has admin privileges (`[bot].is_admin`).  |
| `timeout`  | Heartbeat timeout in milliseconds (see *Keeping the Session Alive*). |

| Status | Meaning                                                     |
|--------|-------------------------------------------------------------|
| `403`  | Wrong API key.                                              |
| `404`  | Bot API is disabled (`[bot].apikey` is empty).              |
| `405`  | Wrong HTTP method — only `POST` is accepted.                |
| `422`  | Missing/invalid JSON body.                                  |

Calling `/bot/auth` while a bot session is already online **replaces** it:
the old session is kicked (old token immediately stops working) and a fresh
token is issued. This makes bot restarts painless.

### Authenticating REST requests

Use HTTP Basic Auth with `nick` as username and `token` as password:

```bash
curl -u YACS_Bot:$TOKEN http://localhost:8080/api/me
```

Failed or missing credentials return `401`; insufficient privilege returns `403`.

### Authenticating the Socket.IO connection

Pass the credentials in the connection `auth` payload:

```python
client.connect(BASE_URL, auth={'nick': nick, 'token': token})
```

The server **rejects the connection** (client sees `connect_error`) when:

- the nick is unknown or the token doesn't match;
- the session's last heartbeat is older than `timeout` ms;
- the session already has a live socket attached (one socket per session).

### Keeping the Session Alive

Emit a `heartbeat` event regularly:

```json
{ "nick": "YACS_Bot", "token": "token" }
```

A session whose last heartbeat is older than `timeout` milliseconds is
garbage-collected. The official web client beats every
`max(timeout / 3, 500)` ms — do the same to leave margin for jitter.

If the session dies (GC, kicked by an admin, or replaced by a re-auth), the
socket is disconnected after a `kicked` event. Recovery procedure is always
the same: `POST /bot/auth` again, reconnect the socket with the new token.

## REST API

All endpoints below require Basic Auth unless marked **public**.
`400`/`422` responses carry a JSON body of the form `{"errors": ...}`.

### Session & Presence

#### `GET /api/me`

Returns information about the current session.

```json
{ "nick": "YACS_Bot", "is_admin": true, "timeout": 5000 }
```

#### `GET /fellows`

Returns the nicks currently in the channel this session has joined.

```json
{ "fellows": ["alice", "YACS_Bot"] }
```

Returns `404` if the session hasn't joined any channel yet.

### Channels

#### `GET /channels`

Lists visible channels. Non-admin sessions only see public channels;
admin sessions additionally see admin-only ones.

```json
[
  { "id": 1, "name": "Default Channel", "is_admin": false },
  { "id": 2, "name": "ops", "is_admin": true }
]
```

`is_admin` here describes the **channel** (admin-only), not your session.
Channel IDs start at `1`; `0` is reserved for "no channel".

### Messages

#### `GET /messages/<channel_id>?count=15&offset=0`

Fetches message history, **newest first**. Both query parameters are
optional; `count` defaults to `15`, `offset` to `0`.

```json
[
  {
    "id": 128,
    "author": "alice",
    "datetime": "2026-08-16 08:30:00",
    "body": "hello <strong>world</strong>",
    "attachments": ["8b8f1c2e-..."]
  }
]
```

- `body` is **rendered HTML** (BBCode already processed server-side).
- `attachments` is a list of resource UUIDs (possibly empty).
- Returns `404` for channel `0`, `403` for admin-only channels without
  admin privilege.

#### `GET /message/<id>`

Fetches a single message in the same shape as above. Returns `404` if the
message doesn't exist or is deleted, `403` if it lives in an admin-only
channel and the session isn't admin.

### Uploads

Sending a message with attachments is a three-step dance:

```
POST /cache_upload ──► POST /submit_upload?submit=<uuid> ──► emit msg_send
                                                              (attachments=[uuid])
```

#### `POST /cache_upload`

Stages a file in memory. The request must be `multipart/form-data` with a
single part named `file`.

```json
{ "uuid": "8b8f1c2e-7f0a-4b4d-9a0c-3d2f0d2d2a11", "file_name": "photo.png" }
```

- `file_name` may differ from the original: it is passed through
  `secure_filename`.
- `400` — no file, or file larger than `[res].size_max` megabytes.
- `429` — another upload for this session is still in flight (one at a time).

#### `POST /submit_upload?submit=<uuid>`

Persists a staged file to disk and makes it attachable. Returns `200`, or
`400` if the UUID isn't staged.

#### `POST /submit_upload?recall=<uuid>`

Discards a staged file. Returns `200`, or `400` if the UUID isn't staged.

### Resources (public)

Resources are accessible **without authentication**, addressed only by
their UUID — by design, since YACS holds no cookie sessions. Don't upload
anything you wouldn't want public.

#### `GET /resource_meta/<resource_id>`

```json
{ "filename": "photo.png", "mime": "image/png" }
```

Returns `404` for unknown or expired resources.

#### `GET /resource/<resource_id>`

Returns the raw file with its stored MIME type, `404` if missing/expired.

### Admin Endpoints

These require a session with `is_admin = true` (i.e. `[bot].is_admin = true`
in the server config). Non-admin sessions get `403`.

| Endpoint                       | Body (JSON)                        | Effect                                  |
|--------------------------------|------------------------------------|-----------------------------------------|
| `POST /channel`                | `{ "name": "new-channel" }`        | Creates a public channel.               |
| `PUT /channel`                 | `{ "id": 2, "name": "renamed" }`   | Renames a channel.                      |
| `PUT /channel`                 | `{ "sw_priv": 2 }`                 | Toggles the channel's admin-only flag.  |
| `DELETE /channel`              | `{ "id": 2 }`                      | Soft-deletes a channel.                 |
| `DELETE /online/<name>`        | —                                  | Kicks the user `name` out of the room.  |
| `DELETE /message/<id>`         | —                                  | Deletes a message (see note below).     |
| `DELETE /resource/<id>`        | —                                  | Marks a resource expired.               |

All return `200` on success and `400` on invalid input. Notes:

- Channel names must match `[^\x00-\x1f\x7f]{1,32}` (1–32 chars, no control
  characters).
- Deleting a message also expires its attachments and broadcasts a
  `msg_delete` event to the channel.
- Expiring a resource only flips a flag; actual disk cleanup happens when
  the operator runs `yacscript gc`.
- Channel changes made through these endpoints do **not** automatically
  notify clients — see the `updating_channel` socket event below for what
  you can (and can't) do about that.

## Socket.IO Events

Connect to the default namespace `/` with `auth = {"nick": nick, "token": token}`.

Every client → server event below carries the credentials (`nick` and
`token` for `heartbeat`/`sw_channel`; `author` and `token` for `msg_send`).
Invalid or unauthorized payloads are **silently dropped** — there are no
error callbacks, so double-check your payloads against this reference.

### Client → Server

#### `sw_channel` — join/switch channel

```json
{ "nick": "YACS_Bot", "token": "...", "to": 1, "rejoin": false }
```

- `to` must be the ID of an existing channel visible to this session
  (admins may join admin-only channels).
- On a channel change, the server emits `leaving` to the old room and
  `joining` to the new one.
- `rejoin: true` re-announces presence when already in `to` — useful after
  a reconnect.

#### `msg_send` — send a message

```json
{
  "author": "YACS_Bot",
  "token": "...",
  "body": "hello [b]world[/b]",
  "attachments": ["8b8f1c2e-7f0a-4b4d-9a0c-3d2f0d2d2a11"]
}
```

- `body`: raw BBCode, 1–4000 characters, not all whitespace. Rendered
  server-side, persisted, then broadcast.
- `attachments`: optional list of UUIDs previously persisted via
  `submit_upload`.
- The message lands in the channel this session currently occupies; nothing
  is sent (and nothing is stored) if validation fails.

#### `heartbeat` — keep-alive

```json
{ "nick": "YACS_Bot", "token": "..." }
```

Beat every `max(timeout / 3, 500)` ms. See *Keeping the Session Alive*.

#### `updating_channel` — request a channel-list refresh

No payload. The server replies with a `channel_updated` event **to the
emitter only** — despite the name, this is not a broadcast, and the server
does not restrict who may emit it.

### Server → Client

| Event             | Payload                                            | Fired when                                            |
|-------------------|----------------------------------------------------|-------------------------------------------------------|
| `msg_deliver`     | `{id, author, datetime, body, attachments}`        | A message was sent to a channel you're in.            |
| `msg_delete`      | `{id}`                                             | An admin deleted a message in a channel you're in.    |
| `joining`         | `{target}`                                         | `target` (a nick) joined your channel.                |
| `leaving`         | `{target}`                                         | `target` left your channel or logged out.             |
| `kicked`          | —                                                  | Your session was killed; the socket disconnects next. |
| `channel_updated` | —                                                  | Sent back in reply to your own `updating_channel`; re-fetch `GET /channels`. |

`msg_deliver` uses the same message shape as the REST message endpoints
(rendered HTML body, UTC `datetime` as `YYYY-MM-DD HH:MM:SS`). You will
receive your own messages too — filter by `author` if your bot shouldn't
react to itself.

## Message Format & BBCode

Message bodies are BBCode, rendered to HTML **on the server**. Raw HTML in
the body is escaped. The officially supported tags are:

| Tag      | Usage                                                            |
|----------|------------------------------------------------------------------|
| `b`      | `[b]bold[/b]`                                                    |
| `i`      | `[i]italic[/i]`                                                  |
| `u`      | `[u]underline[/u]`                                               |
| `s`      | `[s]strike[/s]`                                                  |
| `hr`     | `[hr]`                                                           |
| `sub`    | `x[sub]3[/sub]`                                                  |
| `sup`    | `x[sup]3[/sup]`                                                  |
| `list/*` | `[list][*] item[/list]`                                          |
| `quote`  | `[quote]hello[/quote]`                                           |
| `color`  | `[color=red]red[/color]`                                         |
| `url`    | `[url=example.com]Example[/url]`                                 |
| `ref`    | `[ref=128]` — references message #128 as a clickable popup anchor |

## Limits & Constraints

| Thing                  | Constraint                                                |
|------------------------|-----------------------------------------------------------|
| Nick (incl. bot name)  | `^[A-Za-z0-9_]{3,16}$`                                    |
| Channel name           | 1–32 chars, no control characters                         |
| Message body           | ≤ 4000 chars (raw BBCode), non-blank                      |
| Upload size            | ≤ `[res].size_max` MB per file                            |
| Concurrent uploads     | 1 per session (`429` otherwise)                           |
| Heartbeat              | at least 1 per `timeout` ms; recommended `timeout / 3`    |
| Socket connections     | 1 live socket per session                                 |
| Bot name reservation   | humans can never register `[bot].name` (case-insensitive) |

## Minimal Example

```python
import threading, time
import requests, socketio

BASE, APIKEY = 'http://localhost:8080', 'a-long-random-key'

# 1. Exchange the API key for a session.
s = requests.post(f'{BASE}/bot/auth', json={'apikey': APIKEY}).json()
creds = {'nick': s['nick'], 'token': s['token']}
client = socketio.Client()

# 2. Keep the session alive.
def beat():
    while True:
        client.emit('heartbeat', creds)
        time.sleep(max(s['timeout'] / 3000, 0.5))

@client.on('connect')
def on_connect():
    client.emit('sw_channel', {**creds, 'to': 1})
    threading.Thread(target=beat, daemon=True).start()

# 3. React to messages.
@client.on('msg_deliver')
def on_msg(msg):
    if msg['author'] != s['nick']:
        client.emit('msg_send', {**creds, 'body': f"echo: {msg['body']}"})

client.connect(BASE, auth=creds)
client.wait()
```

A variant with more explanation lives in the [README](../README.md).


