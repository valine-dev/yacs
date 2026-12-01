import re
import secrets
import uuid
from base64 import b64encode
from datetime import UTC, datetime
from functools import wraps
from hmac import compare_digest
from os import path, remove, replace
from string import ascii_lowercase, ascii_uppercase
from time import time
from collections import OrderedDict

import bbcode
from flask import (Response, redirect, render_template,
                   request, send_file, jsonify, current_app, Blueprint, g)
from flask.views import MethodView
from flask_socketio import (emit, join_room,
                            leave_room, disconnect, Namespace)
from webargs import fields, validate
from webargs.flaskparser import use_args, use_kwargs
from werkzeug.utils import secure_filename
from captcha.image import ImageCaptcha

from .db import get_db


routes = Blueprint('routes', __name__)

# Caches
candidates: OrderedDict = OrderedDict()
online = dict()
login_failures: dict[str, list[float]] = {}

# init parser
parser = bbcode.Parser()


# --- HELPER FUNCTIONS ---

REF_ID_RE = re.compile(r'\d{1,10}')
CHANNEL_NAME_RE = re.compile(r'[^\x00-\x1f\x7f]{1,32}')
MSG_BODY_MAX = 4000

# Now pending files are on-disk instead of stuffing into your precious RAM space bruh.
PENDING_SUBDIR = '.pending'
UPLOAD_CHUNK_SIZE = 64 * 1024
MAX_UPLOAD_OVERHEAD = 1024 * 1024
INLINE_MIME_BY_EXT = {
    '.png': 'image/png',
    '.jpg': 'image/jpeg',
    '.jpeg': 'image/jpeg',
    '.gif': 'image/gif',
    '.webp': 'image/webp',
    '.avif': 'image/avif',
    '.bmp': 'image/bmp',
    '.mp4': 'video/mp4',
    '.webm': 'video/webm',
    '.ogv': 'video/ogg',
    '.mp3': 'audio/mpeg',
    '.ogg': 'audio/ogg',
    '.oga': 'audio/ogg',
    '.opus': 'audio/ogg',
    '.wav': 'audio/wav',
    '.m4a': 'audio/mp4',
    '.flac': 'audio/flac',
}

# Preventing injection obviously.
LOGIN_FAILURES = {
    'bad_phrase': 'Wrong passphrase. Please try again.',
    'captcha': 'CAPTCHA failed. Please try again.',
    'user_exists': 'User with this nickname already exists. Please try again.',
    'rate_limited': 'Too many failed attempts. Please try again later.',
}

def render_ref(tag_name, value, options, parent, context):
    ref_id = options.get('ref')
    if ref_id is not None and REF_ID_RE.fullmatch(str(ref_id)):
        return f'<span class="reference" data-ref="{ref_id}">{ref_id}</span>'
    return ''

parser.add_formatter('ref', render_ref, standalone=True)

def get_channel_member(channel_id: int):
    resp = []
    for k, v in online.items():
        cid = v['channel']
        if cid == channel_id:
            resp.append(k)
    return resp


def push_candidate(identifier, challenge, time):
    if len(candidates) >= current_app.config['captcha']['max_cache']:
        candidates.popitem(last=False)
    candidates[identifier] = (challenge, time)


def verify_candidate(identifier, challenge, time):
    try:
        candidate = candidates.pop(identifier)
    except KeyError:
        return False
    if (time - candidate[1]) > current_app.config['captcha']['expire']:
        return False
    if challenge == candidate[0]:
        return True
    return False


# Rate limiter

def phrase_matches(given, expected) -> bool:
    '''Constant-time passphrase comparison that also accepts non-ASCII text.'''
    if not isinstance(given, str) or not isinstance(expected, str):
        return False
    return compare_digest(given.encode('utf-8'), expected.encode('utf-8'))


def login_failure_keys(nick: str) -> list[str]:
    return [f'ip:{request.remote_addr or "unknown"}', f'nick:{nick}']


def login_rate_limited(nick: str) -> bool:
    limit = current_app.config['app']['auth_fail_limit']
    window = current_app.config['app']['auth_fail_window']
    now = time()
    for key in login_failure_keys(nick):
        recent = [stamp for stamp in login_failures.get(key, ()) if now - stamp < window]
        if recent:
            login_failures[key] = recent
        else:
            login_failures.pop(key, None)
        if len(recent) >= limit:
            return True
    return False


def record_login_failure(nick: str) -> None:
    now = time()
    for key in login_failure_keys(nick):
        login_failures.setdefault(key, []).append(now)
    # Keep the in-memory table bounded when an attacker rotates IPs/nicknames.
    if len(login_failures) > 10000:
        window = current_app.config['app']['auth_fail_window']
        for key in [k for k, stamps in login_failures.items() if not stamps or now - stamps[-1] >= window]:
            login_failures.pop(key, None)


def clear_login_failures(nick: str) -> None:
    # A successful login proves ownership of the nickname, not of the IP.
    # Keep the IP bucket intact so a guest login cannot reset brute-force
    # protection for the admin phrase.
    login_failures.pop(f'nick:{nick}', None)


def pending_dir() -> str:
    return path.abspath(path.join(current_app.config['res']['path'], PENDING_SUBDIR))


def extension_of(name: str) -> str:
    return path.splitext(name)[1]


def mime_for_name(name: str) -> str:
    '''Derive the served MIME type from the extension, never from the client.'''
    return INLINE_MIME_BY_EXT.get(extension_of(name).lower(), 'application/octet-stream')


def clean_user(name):
    item = online.pop(name)
    for pending in item.get('files_pending', {}).values():
        try:
            remove(pending['path'])
        except OSError:
            pass
    if item['channel'] != 0:
        emit('leaving', {'target': name},
             to=item['channel'], namespace=item['namespace'])
        leave_room(
            item['channel'],
            item['sid'],
            item['namespace']
        )
    try:
        emit(
            'kicked',
            to=item['sid'],
            namespace=item['namespace']
        )
        disconnect(
        item['sid'],
        item['namespace']
        )
    except:
        current_app.logger.warning(f"Failed sending kicking event to {name}.")
    current_app.logger.info(f'User {name} logged out.')


def time_milisecond():
    return round(time() * 1000)


def garbage_collect():
    for k, v in list(online.items()):
        if (time_milisecond() - v['last_heartbeat']) > current_app.config['app']['timeout']:
            clean_user(k)


@routes.errorhandler(422)
@routes.errorhandler(400)
def handle_error(err):
    data = getattr(err, 'data', {}) or {}
    headers = data.get('headers', None)
    messages = data.get('messages', ['Invalid request.'])
    if headers:
        return jsonify({'errors': messages}), err.code, headers
    else:
        return jsonify({'errors': messages}), err.code


@routes.errorhandler(413)
def handle_too_large(err):
    return jsonify({'errors': ['File too large.']}), 413


# Tell the browser we're not in danger, WE ARE THE DANGER.
@routes.after_app_request
def set_security_headers(resp):
    if request.endpoint == 'routes.get_resource':
        # User-supplied files are untrusted documents: give them an opaque
        # origin and forbid every subresource.
        resp.headers['Content-Security-Policy'] = "sandbox; default-src 'none'"
        resp.headers['Cross-Origin-Resource-Policy'] = 'same-origin'
    else:
        # style-src keeps 'unsafe-inline' because the bbcode [color] formatter
        # emits style= attributes (values are whitelist-validated by the
        # library). img-src data: is needed for the CAPTCHA data URI.
        # connect-src keeps ws:/wss: because 'self' does not match WebSocket
        # schemes in every browser; tightening it needs browser testing.
        resp.headers['Content-Security-Policy'] = (
            "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
            "img-src 'self' data:; media-src 'self'; font-src 'self'; "
            "connect-src 'self' ws: wss:; object-src 'none'; base-uri 'none'; "
            "frame-src 'none'; frame-ancestors 'none'; form-action 'self'"
        )
    resp.headers['X-Content-Type-Options'] = 'nosniff'
    resp.headers['Referrer-Policy'] = 'same-origin'
    resp.headers['X-Frame-Options'] = 'DENY'
    return resp

# --- WRAPPERS ---


def get_authorized_user():
    '''Return (nick, user) if Basic-auth credentials match an online user, else None.'''
    auth = request.authorization
    if not auth or not auth.username or not auth.password:
        return None
    user = online.get(auth.username)
    if user is None:
        return None
    if not compare_digest(user['token'], auth.password):
        return None
    return (auth.username, user)


def login_required(f):
    @wraps(f)
    def decorated(*args, **kwargs):
        result = get_authorized_user()
        if result is None:
            return Response(status=401)
        g.nick, g.user = result
        return f(*args, **kwargs)
    return decorated


def admin_required(f):
    @wraps(f)
    def decorated(*args, **kwargs):
        result = get_authorized_user()
        if result is None:
            return Response(status=401)
        if not result[1]['is_admin']:
            return Response(status=403)
        g.nick, g.user = result
        return f(*args, **kwargs)
    return decorated


# --- VIEW ROUTES ---
# ROUTES HERE ARE SPECIFIALLY FOR RENDERING VIEWS

@routes.route('/')
def landing_page():
    # Only fixed, server-defined messages are rendered; the query string is
    # used as a lookup key and never echoed back into the page.
    failed = LOGIN_FAILURES.get(request.args.get('failed', default=''))
    # making captcha
    identifier = str(uuid.uuid4())
    challenge = ''.join(secrets.choice(
        current_app.config['runtime']['challenge_set']) for _ in range(current_app.config['captcha']['length']))
    push_candidate(identifier, challenge, time())
    image_captcha = ImageCaptcha()
    data = image_captcha.generate(challenge).read()
    captcha_data = b64encode(data).decode()
    return render_template(
        'index.jinja',
        title=current_app.config['custom']['title'],
        captcha=captcha_data,
        identifier=identifier,
        failed=failed
    )


LOGIN_FORM = {
    'nick': fields.Str(required=True, validate=[validate.Length(min=3, max=16), validate.ContainsOnly(list(ascii_lowercase + ascii_uppercase + '0123456789_'))]),
    'phrase': fields.Str(load_default=''),
    'captcha': fields.Str(required=True),
    'identifier': fields.Str(required=True)
}


@routes.route('/auth', methods=['POST'])
@use_args(LOGIN_FORM, location='form')
def auth(form):
    nick = form['nick']
    if login_rate_limited(nick):
        return redirect('/?failed=rate_limited')

    # Verify (and therefore consume) the CAPTCHA *before* checking the
    # passphrase. Otherwise a wrong passphrase returns without touching the
    # challenge, letting an attacker brute-force the phrase with one CAPTCHA.
    if not verify_candidate(form['identifier'], form['captcha'], time()):
        return redirect('/?failed=captcha')

    is_admin = phrase_matches(
        form['phrase'], current_app.config['app']['admin_phrase'])
    if not is_admin:
        reserved_phrase = current_app.config['reserved'].get(nick)
        if reserved_phrase is not None:
            authorized = phrase_matches(form['phrase'], reserved_phrase)
        else:
            authorized = phrase_matches(
                form['phrase'], current_app.config['app']['user_phrase'])
        if not authorized:
            record_login_failure(nick)
            return redirect('/?failed=bad_phrase')

    garbage_collect()
    if nick in online.keys():
        return redirect('/?failed=user_exists')
    token = str(uuid.uuid4())
    online[nick] = dict(
        token=token,
        is_admin=is_admin,
        last_heartbeat=time_milisecond(),
        files_pending=dict(),
        channel=0,
        sid=None,
        namespace=None,
        is_uploading=False,
        is_alive=False
    )
    clear_login_failures(nick)
    current_app.logger.info(f'User {nick} logged in.')
    # Hand the credentials over through the page body instead of the URL,
    # so the token never lands in browser history, referers or logs.
    return render_template('handoff.jinja', nick=nick, token=token)


@routes.route('/room-preview', methods=['POST', 'GET'])
def room_preview():
    # Now you need to explicitly opt-in room preview.
    if not current_app.config['app'].get('enable_room_preview', False):
        return Response(status=404)
    name = 'test_' + ''.join(secrets.choice(ascii_lowercase) for _ in range(5))
    token = str(uuid.uuid4())
    online[name] = {
        'token': token,
        'is_admin': True,
        'last_heartbeat': time_milisecond(),
        'files_pending': dict(),
        'channel': 0,
        'sid': None,
        'namespace': None,
        'is_uploading': False,
        'is_alive': False,
    }
    return render_template('handoff.jinja', nick=name, token=token)


@routes.route('/room')
def room_view():
    # The room page is a static shell: all per-user data is fetched by the
    # client script via authenticated APIs, so there is nothing to check here.
    return render_template(
        'room.jinja',
        title=current_app.config['custom']['title'],
        emotes=current_app.config['custom']['emoticons'],
        motd=current_app.config['custom']['motd'],
    )

# --- SECRET API ---
# ROUTES HERE NEED TO BE CALLED BY LOGGED IN CLIENT SCRIPT


@routes.route('/api/me')
@login_required
def get_me():
    return {
        'nick': g.nick,
        'is_admin': bool(g.user['is_admin']),
        'timeout': current_app.config['app']['timeout'],
    }


@routes.route('/channels')
@login_required
def get_channels():
    conn = get_db()
    res = conn.execute(
        'SELECT * FROM CHANNEL WHERE IS_DELETED=0 AND (ADMIN_ONLY=0 OR ?=1)', (g.user['is_admin'],))
    channels = []
    for row in res.fetchall():
        channels.append({
            'id': row[0],
            'name': row[1],
            'is_admin': bool(row[3])
        })
    return channels


@routes.route('/cache_upload', methods=['POST'])
@login_required
def upload_cache():
    uploader = g.get('nick')
    user = online.get(uploader)
    if user is None:
        return Response(status=401)
    if user['is_uploading']:
        return Response(status=429)

    # Serialize uploads per user, and always release the lock below.
    user['is_uploading'] = True
    staged_path = None
    try:
        file = request.files.get("file", default=None)
        if file is None or not file.filename:
            return Response(status=400)

        name = secure_filename(file.filename)
        if not name:
            return Response(status=400)

        pending = user['files_pending']
        if len(pending) >= current_app.config['res']['max_pending_files']:
            return Response(status=429)
        max_bytes = current_app.config['runtime']['PENDING_MAX_BYTE']
        used = sum(item['size'] for item in pending.values())
        if used >= max_bytes:
            return Response(status=413)

        size_limit = min(current_app.config['runtime']['SIZE_MAX_BYTE'], max_bytes - used)
        resource_id = str(uuid.uuid4())
        staged_path = path.join(pending_dir(), f'{resource_id}.part')

        # Stream to disk with a hard cap: never read the whole upload into RAM.
        written = 0
        with open(staged_path, 'xb') as staged:
            while True:
                chunk = file.stream.read(UPLOAD_CHUNK_SIZE)
                if not chunk:
                    break
                written += len(chunk)
                if written > size_limit:
                    return Response(status=413)
                staged.write(chunk)

        pending[resource_id] = {
            'name': name,
            'mime': mime_for_name(name),
            'size': written,
            'path': staged_path,
        }
        staged_path = None  # ownership transferred to files_pending
        return {'uuid': resource_id, 'file_name': name}
    finally:
        if staged_path is not None:
            try:
                remove(staged_path)
            except OSError:
                pass
        user['is_uploading'] = False


@routes.route('/submit_upload', methods=['POST'])
@login_required
def upload_submit():
    user = online.get(g.get('nick'))
    if user is None:
        return Response(status=401)
    pending = user['files_pending']

    recall = request.args.get('recall', default=None)
    submit = request.args.get('submit', default=None)

    if recall:
        entry = pending.pop(recall, None)
        if entry is None:
            return Response(status=400)
        try:
            remove(entry['path'])
        except OSError as e:
            current_app.logger.warning(f'Failed to remove staged upload {recall}: {e}')
        return Response(status=200)

    if submit:
        entry = pending.pop(submit, None)
        if entry is None:
            return Response(status=400)

        # The staged file already lives on disk; move it into place without
        # ever loading the payload into memory.
        extension = extension_of(entry['name'])
        file_path = path.abspath(path.join(
            current_app.config['res']['path'], f'{submit}{extension}'))
        try:
            replace(entry['path'], file_path)
            conn = get_db()
            conn.execute(
                'INSERT INTO RESOURCE (UUID, FILE_NAME, MIME_TYPE) VALUES (?, ?, ?);',
                (submit, entry['name'], entry['mime'])
            )
        except Exception as e:
            current_app.logger.error(f'Failed to commit resource {submit}: {e}')
            for candidate in (file_path, entry['path']):
                try:
                    remove(candidate)
                except OSError:
                    pass
            return Response(status=500)
        return Response(status=200)
    return Response(status=400)


@routes.route('/messages/<int:channel_id>')
@use_kwargs({'count': fields.Int(load_default=15), 'offset': fields.Int(load_default=0)}, location='query')
@login_required
def get_messages(channel_id, count, offset):
    if channel_id == 0:
        return Response(status=404)

    # check your fucking privilege
    nick = g.get('nick')
    conn = get_db()
    cur = conn.execute(
        'SELECT ADMIN_ONLY FROM CHANNEL WHERE ID=?;', (channel_id,))
    row = cur.fetchone()
    if row is None:
        return Response(status=403)
    priv = row[0]
    if priv == 1 and online[nick]['is_admin'] == 0:
        return Response(status=403)

    # get latest message first
    res = conn.execute(
        'SELECT * FROM CHAT WHERE CHANNEL_ID=? AND IS_DELETED=0 ORDER BY ID DESC LIMIT ? OFFSET ?;', (channel_id, count, offset))
    res = res.fetchall()
    # Process BBCODE
    resp = []
    for row in res:
        cur = conn.execute(
            'SELECT RESOURCE_ID FROM ATTACHMENT WHERE CHAT_ID=?;', (row[0],))
        cur = cur.fetchall()
        attachments = [x[0] for x in cur]
        msg = {
            'id': row[0],
            'author': row[4],
            'datetime': row[2],
            'body': row[1],
            'attachments': attachments
        }
        resp.append(msg)
    return resp

@routes.route('/message/<int:id>')
@login_required
def get_message(id: int):
    conn = get_db()
    cur = conn.execute('SELECT * FROM CHAT WHERE ID=? AND IS_DELETED=0', (id,))
    msg = cur.fetchone()
    if not msg:
        return Response(status=404)
    cur = conn.execute('SELECT ADMIN_ONLY FROM CHANNEL WHERE ID=(SELECT CHANNEL_ID FROM CHAT WHERE ID=?)', (id,))
    priv = cur.fetchone()[0]
    user = online.get(g.get('nick', None))
    if user is None:
        return Response('Not really possible????', status=403)
    if priv > user['is_admin']:
        return Response(status=403)
    cur = conn.execute('SELECT RESOURCE_ID FROM ATTACHMENT WHERE CHAT_ID=?', (id,))
    res = cur.fetchall()
    attachments = [x[0] for x in res]
    msg = {
            'id': msg[0],
            'author': msg[4],
            'datetime': msg[2],
            'body': msg[1],
            'attachments': attachments
        }
    return msg


@routes.route('/fellows')
@login_required
def get_fellows():
    user = g.get('nick')
    channel = online[user]['channel']
    if channel == 0:
        return Response(status=404)
    return {'fellows': get_channel_member(channel)}

# --- PUBLIC APIS ---


@routes.route('/resource_meta/<resource_id>')
def get_resource_meta(resource_id):
    conn = get_db()
    row = conn.execute(
        'SELECT FILE_NAME FROM RESOURCE WHERE IS_EXPIRED=0 AND UUID=?;', (resource_id, ))
    row = row.fetchone()
    if not row:
        return Response(status=404)
    return {
        'filename': row[0],
        'mime': mime_for_name(row[0])
    }


@routes.route('/resource/<resource_id>')
def get_resource(resource_id):
    conn = get_db()
    row = conn.execute(
        'SELECT FILE_NAME FROM RESOURCE WHERE IS_EXPIRED=0 AND UUID=?;', (resource_id, ))
    row = row.fetchone()
    if not row:
        return Response(status=404)

    name = row[0]
    extension = extension_of(name)
    file_path = path.abspath(path.join(
        current_app.config['res']['path'],
        f'{resource_id}{extension}'
    ))

    if not path.isfile(file_path):
        try:
            conn.execute(
                'UPDATE RESOURCE SET IS_EXPIRED=1 WHERE UUID=?;',
                (resource_id, )
            )
        except Exception as e:
            current_app.logger.error(
                f'Error expiring missing resource {resource_id} with exception {e}')
        return Response(status=404)

    # Only a small media allowlist is rendered inline; every other upload is
    # an attachment with an octet-stream type, so uploaded HTML/JS/SVG can
    # never execute as a same-origin document.
    mime = mime_for_name(name)
    return send_file(
        file_path,
        mimetype=mime,
        as_attachment=(mime == 'application/octet-stream'),
        download_name=name,
    )

# --- ADMIN APIS ---


class ChannelAPI(MethodView):
    decorators = [admin_required]

    def post(self):
        data = request.get_json(silent=True) or {}
        name = data.get('name')
        if not isinstance(name, str) or not CHANNEL_NAME_RE.fullmatch(name):
            return Response(status=400)
        conn = get_db()
        conn.execute(
            'INSERT INTO CHANNEL (NAME, ADMIN_ONLY) VALUES (?, 0)', (name, ))
        return Response(status=200)

    def put(self):
        data = request.get_json(silent=True) or {}
        conn = get_db()
        if 'sw_priv' in data:
            try:
                id = int(data['sw_priv'])
            except (TypeError, ValueError):
                return Response(status=400)
            conn.execute(
                'UPDATE CHANNEL SET ADMIN_ONLY = 1 - ADMIN_ONLY WHERE ID=?;',
                (id,)
            )
            return Response(status=200)
        if 'name' in data and 'id' in data:
            name = data['name']
            if not isinstance(name, str) or not CHANNEL_NAME_RE.fullmatch(name):
                return Response(status=400)
            try:
                id = int(data['id'])
            except (TypeError, ValueError):
                return Response(status=400)
            conn.execute(
                'UPDATE CHANNEL SET NAME=? WHERE ID=?;',
                (name, id)
            )
            return Response(status=200)
        return Response(status=400)

    def delete(self):
        data = request.get_json(silent=True) or {}
        raw_id = data.get('id')
        if raw_id is None:
            return Response(status=400)
        try:
            id = int(raw_id)
        except (TypeError, ValueError):
            return Response(status=400)
        conn = get_db()
        conn.execute(
            'UPDATE CHANNEL SET IS_DELETED=1 WHERE ID=?;',
            (id, )
        )
        return Response(status=200)


routes.add_url_rule('/channel', view_func=ChannelAPI.as_view('channel'))


@routes.route('/online/<name>', methods=['DELETE'])
@admin_required
def kick_user(name):
    if name in online.keys():
        clean_user(name)
        return Response(status=200)
    return Response(status=400)


@routes.route('/resource/<res_id>', methods=['DELETE'])
@admin_required
def delete_resource(res_id):
    conn = get_db()
    try:
        conn.execute(
            'UPDATE RESOURCE SET IS_EXPIRED=1 WHERE UUID=?;',
            (res_id, )
        )
    except Exception as e:
        current_app.logger.error(
            f'Error deleting resource {res_id} with exception {e}')
        return Response(status=400)
    return Response(status=200)


@routes.route('/message/<int:id>', methods=['DELETE'])
@admin_required
def delete_msg(id: int):
    conn = get_db()
    try:
        conn.execute(
            'UPDATE CHAT SET IS_DELETED=1 WHERE ID=?;',
            (id, )
        )
    except Exception as e:
        current_app.logger.error(f'Error deleting msg {id} with exception {e}')
        return Response(status=400)
    else:
        # Cleaning up attachments
        attachs_cur = conn.execute(
            'SELECT RESOURCE_ID FROM ATTACHMENT WHERE CHAT_ID=?',
            (id, )
        )
        attachs = attachs_cur.fetchall()
        for attach in attachs:
            try:
                conn.execute(
                    'UPDATE RESOURCE SET IS_EXPIRED=1 WHERE UUID=?;',
                    attach
                )
            except:
                current_app.logger.warning(
                    f'Marking {attach[0]} to expired failed.')

        cur = conn.execute(
            'SELECT CHANNEL_ID FROM CHAT WHERE ID=?',
            (id, )
        )
        channel = cur.fetchone()[0]
        emit(
            'msg_delete',
            {'id': id},
            namespace='/',
            to=channel
        )
    return Response(status=200)


# --- SOCKET EVENTS ---

class MessageNamespace(Namespace):
    def on_connect(self, auth):
        if online.get(auth['nick'], None) is None:
            return False
        try:
            if online[auth['nick']]['token'] != auth['token']:
                return False
        except:
            return False

        try:
            # to make static checking happy
            online[auth['nick']]['sid'] = getattr(request, 'sid', None)
            online[auth['nick']]['namespace'] = getattr(
                request, 'namespace', None)
        except:
            return False
        else:
            if (time_milisecond() - online[auth['nick']]['last_heartbeat']) > current_app.config['app']['timeout']:
                clean_user(auth['nick'])
                return False
            if online[auth['nick']]['is_alive']:
                return False
            current_app.logger.info(f'User {auth['nick']} connected.')
            online[auth['nick']]['is_alive'] = True

    def on_disconnect(self, reason):
        nick = None
        for k, v in online.items():
            if v["sid"] == getattr(request, 'sid', None):
                nick = k
        if nick:
            current_app.logger.info(f'User {nick} disconnected. {reason}')
            online[nick]['is_alive'] = False
            online[nick]['last_heartbeat'] = time_milisecond()

    def on_sw_channel(self, json):
        try:
            if json['token'] != online[json['nick']]['token']:
                return False
        except:
            return False

        user = json['nick']
        try:
            to = json['to']
        except (TypeError, ValueError):
            return False
        is_admin = online[user]['is_admin']
        conn = get_db()
        if is_admin:
            res = conn.execute('SELECT ID FROM CHANNEL WHERE IS_DELETED=0;')
        else:
            res = conn.execute(
                'SELECT ID FROM CHANNEL WHERE IS_DELETED=0 AND ADMIN_ONLY=0;')
        ids = [x[0] for x in res.fetchall()]

        if to not in ids:
            return False

        current_channel = online[user]['channel']
        if current_channel != to:
            if current_channel != 0:
                leave_room(current_channel)
                emit('leaving', {'target': user}, to=current_channel)
            online[user]['channel'] = to
            emit('joining', {'target': user}, to=to)
        # Room membership is per-connection, so (re)join unconditionally to
        # recover from reconnects; `rejoin` lets the client re-announce itself
        # to the fellows list after a reconnect without a channel change.
        join_room(to)
        if current_channel == to and json.get('rejoin'):
            emit('joining', {'target': user}, to=to)

    def on_msg_send(self, json):
        author: str = json['author']
        token: str = json['token']
        conn = get_db()
        if not author in online.keys():
            return False
        if online[author]['token'] != token:
            return False
        body_raw = json.get('body')
        if not isinstance(body_raw, str) or body_raw.strip() == '':
            return False
        if len(body_raw) > MSG_BODY_MAX:
            return False
        body: str = parser.format(body_raw)
        attachments: list = json.get('attachments', [])
        time: str = datetime.now(UTC).strftime('%Y-%m-%d %H:%M:%S')
        msg = {
            'author': author,
            'datetime': time,
            'body': body,
            'attachments': attachments
        }
        cur = conn.execute('INSERT INTO CHAT (BODY, CHANNEL_ID, AUTHOR) VALUES (?,?,?) RETURNING ID;', (
            body,
            online[author]['channel'],
            author
        ))
        (chat_id, ) = cur.fetchone()
        msg.update({'id': chat_id})
        if attachments != []:
            for a in attachments:
                conn.execute(
                    'INSERT INTO ATTACHMENT (CHAT_ID, RESOURCE_ID) VALUES (?,?);', (chat_id, a))
        emit('msg_deliver', msg, to=online[author]['channel'])

    def on_heartbeat(self, json):
        try:
            if online[json['nick']]['token'] != json['token']:
                return False
        except:
            return False
        online[json['nick']]['is_alive'] = True
        online[json['nick']]['last_heartbeat'] = time_milisecond()

    def on_updating_channel(self):
        emit('channel_updated')
