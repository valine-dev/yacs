# YACS
Yet Another Chatroom Script

Inspired by [LE-CHAT-PHP](https://github.com/DanWin/le-chat-php)

![Splash Screen](docs/the-yacs.jpeg)

## Featuring

- Multiple channels.
- Admins.
- Files and embedded images/videos.
- BBCode.
- CAPTCHA.
- Vanilla HTML & CSS & JS.
- No Cookies, it's bad for your teeth.

## Migrating from Older Versions (IMPORTANT)

**Migrating from 0.3.x**

If you are upgrading from YACS 0.3.x or earlier, your existing database and resource files may not be compatible with the new release. Use the `migrate` command to fix things up **before** starting the server:

```bash
# From venv
(.venv) yacscript migrate --config config.toml

# From source
$ uv run yacscript migrate --config config.toml
```

The `migrate` command will fix the database schema as well as the resource naming. 

It is safe to run `migrate` multiple times — if there is nothing to migrate, no changes will be made anyway.

**Migrating from 0.4.0**

We're currently introducing a lot of breaking update since 0.5.0 regarding certain security issues. Manual interventions are minimal but required. Check lastest `README.md`, especially the <a href="#configuration">configuration section</a>. 

- Inline attachments are now controlled by an allowlist of extensions. Other file types are sanitized.
- A strong admin passphrase is now required to start the server.
- `/auth` is now rate limited.
- `/room-preview` now requires explicit opt-in in config.

## Try It Out Right Now!

Join [The YACS Demo Server](https://chat.valine0x.icu) right now with passphrase **`the-yacs`** to see YACS in action!

## Deployment

### 1. Deploy with venv (Recommended)

Create a venv with python version 3.13 or greater.

```bash
$ python -m venv .venv
```

```bash
# Activate venv in *nix shell (e.g. bash, zsh)
$ source .venv/bin/activate
```

```pwsh
# Activate venv in pwsh
> . .venv\Scripts\Activate.ps1"
```


Then, install the package inside venv.

```bash
(.venv) pip install yacscript
```

Create a configuration file and edit it to your liking.

For reference, see the <a href="#configuration">configuration section</a>.

```bash
(.venv) vi ./config.toml
```

Finally, start the server within the venv:

```bash
(.venv) yacscript start --config config.toml
```

In addition to that, you might want to deploy the program as a daemon. Here's an example of a possible simple unit file for systemd.

Assuming you have installed the venv as `/path/to/.venv`, for example `/opt/yacs/.venv`, making `/path/to/` means `/opt/yacs/` for the setup.

```ini
[Unit]
Description=YACS Service
After=network.target

[Service]
Type=simple
WorkingDirectory=/path/to
Environment="PATH=/path/to/.venv/bin"
ExecStart=/path/to/.venv/bin/yacscript start --config /path/to/config.toml

[Install]
WantedBy=multi-user.target
```

### 2. Deploy from source (with uv)

Deploying from source gives you access to the latest features but may be unstable

To deploy from source, first you need to install uv.

```bash
# Install with pip.
$ pip install uv

# Install on macOS and Linux.
$ curl -LsSf https://astral.sh/uv/install.sh | sh

# Install on Windows.
$ powershell -ExecutionPolicy ByPass -c "irm https://astral.sh/uv/install.ps1 | iex"
```

Then, clone the repo.

```bash
$ git clone https://github.com/valine-dev/yacs.git
$ cd yacs
```

Create a config file, and edit it to your liking.

For reference, see the <a href="#configuration">configuration section</a>.

```bash
$ vi ./config.toml
```

Finally, run the server, dependencies and venv will be installed along the way.

```bash
$ uv run yacscript start --config config.toml
```

Additionally, it's also possible to make a daemon service out of deployment from source.

An example unit file is shown as below.

```ini
[Unit]
Description=YACS Service
After=network.target

[Service]
Type=simple
WorkingDirectory=/path/to/yacs
Environment="PATH=/path/to/yacs/.venv/bin"
# Notice the difference to deploying from package!
ExecStart=/path/to/uv run yacscript start --config /path/to/config.toml

[Install]
WantedBy=multi-user.target
```

## CLI Reference

The `yacscript` command ships with the following subcommands:

- `yacscript start --config config.toml` — Start the YACS server.
- `yacscript gc --config config.toml` — Clean expired resources from disk.
- `yacscript migrate --config config.toml` — Migrate your data from older versions.

In which gc and migrate are mostly safe to run.

## User Manual

Consult <a href="docs/manual.md">User Manual</a> for guidance.

## Configuration

You should at least set a unique `app.admin_phrase` (at least 8 characters, not among some of the well-known placeholder) to start the server!

All possible fields are shown below.

```toml
[flask]
# here you can configure built-in config values defined by flask
DEBUG = false # DO NOT SET TO `true` WHEN EXPOSING TO PUBLIC!

[app]
# The app itself will only exposed through plain HTTP and it's strongly discorage to do so directly to public web. Use a reverse proxy with TLS in front of the app.
ip = "0.0.0.0"
port = 8080

admin_phrase = "CHANGE_ME_ADMIN"
# admin_phrase must be at least 8 characters long and must not be a
# well-known/placeholder value ("admin", "password", "CHANGE_ME_ADMIN", ...).
# The server refuses to start otherwise.
# set user_phrase to empty will expose chatroom to the public
user_phrase = "CHANGE_ME"

log_level = "INFO"
timeout = 5000 # in milisecond, use for heartbeat

# Failed-login throttling, applied per IP and per nickname.
# The counters are kept in memory and reset when the process restarts.
auth_fail_limit = 20
auth_fail_window = 300 # in seconds

# Development only: lets /room-preview create an admin session without any
# credentials. NEVER enable this on a public server.
enable_room_preview = false

# Set to true only when the app is behind a reverse proxy!
# Make sure X-Forwarded-For and X-Forwarded-Host are properly set!
proxy_fix = false

# For socketio connections
# Do set a propper value in production enviroment
cors_allowed_origins = "https://me.example"


[custom]
title = "The YACS"
motd = "Hello!\nRule No.1"

# These are the emotes that will rendered to the webpage 
emoticons = [
    "( ﾟ∀。)",
    "Insert Anything",
    "⭐"
]


[res]
path = "./resource" # Relative to project's root
size_max = 1024 # In Megabytes

# Per-user quota for files staged before they are attached to a message.
max_pending_files = 10
max_pending_mb = 0 # Total staged bytes per user, in Megabytes; 0 = 2 * size_max


[captcha]
length = 4
max_cache = 60
expire = 120 # Expire time in seconds

[captcha.options]
# you don't want to have all of them turn on, it'll be confusing
numbers = false
lowercase = true
uppercase = false

[reserved]
# Having regulars? Don't want your name get stolen? Reserve your name right now! It's free!
# A reserved nickname only accepts its own passphrase (or the admin phrase), so
# the shared user_phrase cannot be used to take it. Nicknames are case-sensitive.
"User01" = "their_passphrase"

[db]
path = "./yacs.db"
```

And, an example config could look like this.

```toml
[flask]
DEBUG = false

[app]
admin_phrase = "this-is-admin"
user_phrase = "hello"

[custom]
title = "My YACS Server"
motd = "Hello!\nRule No.1!"
```

## Acknowledgement
YACS will not be possible without following existing projects.

- [98.css](https://github.com/jdan/98.css)
- [flask](https://github.com/pallets/flask/)
- [bbcode](https://github.com/dcwatson/bbcode)
- [webargs](https://github.com/marshmallow-code/webargs)
- [captcha](https://github.com/lepture/captcha)
- [flask-socketio](https://github.com/miguelgrinberg/flask-socketio)


## Loicense
Oi mate! Got a loicense for that project Govna? Yes, and it is the best one!

YACS is licensed under WTFPL with NO WARRANTY.

<a href="http://www.wtfpl.net/"><img
       src="http://www.wtfpl.net/wp-content/uploads/2012/12/wtfpl-badge-4.png"
       width="80" height="15" alt="WTFPL" /></a>