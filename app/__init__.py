from .app import (routes, MessageNamespace, garbage_collect,
                  MAX_UPLOAD_OVERHEAD, PENDING_SUBDIR)
from copy import deepcopy
from os import makedirs, path, listdir, remove, rename
import re
import click
from flask import Flask
from .definitions import CONFIG_DEFAULT
import tomllib
from werkzeug.middleware.proxy_fix import ProxyFix
from string import ascii_lowercase, ascii_uppercase
from flask_socketio import SocketIO
from .db import init_db, close_db, migrate_db, clean_resources


def deep_update(dst: dict, src: dict) -> None:
    for k, v in src.items():
        if isinstance(v, dict) and isinstance(dst.get(k), dict):
            deep_update(dst[k], v)
        else:
            dst[k] = v


MIN_ADMIN_PHRASE_LENGTH = 8
WEAK_ADMIN_PHRASES = frozenset({
    'admin', 'administrator', 'password', 'passphrase', 'secret',
    'changeme', 'change_me', 'change_me_admin', 'letmein', 'yacs', '12345678',
})
# Same nickname grammar as LOGIN_FORM in app.py (3-16 ASCII letters, digits
# or underscores). A reserved key that fails it could never be used to log in.
RESERVED_NICK_RE = re.compile(r'[A-Za-z0-9_]{3,16}')


def _require_int(value, name: str, minimum: int) -> None:
    if isinstance(value, bool) or not isinstance(value, int) or value < minimum:
        raise RuntimeError(f'{name} must be an integer >= {minimum}.')


def _validate_config(app) -> None:
    '''Refuse to start with a configuration that would be unsafe or crash.'''
    cfg = app.config
    app_cfg = cfg.get('app')
    res_cfg = cfg.get('res')
    captcha_cfg = cfg.get('captcha')
    db_cfg = cfg.get('db')
    reserved_cfg = cfg.get('reserved')
    if not all(isinstance(section, dict)
               for section in (app_cfg, res_cfg, captcha_cfg, db_cfg, reserved_cfg)):
        raise RuntimeError(
            'Malformed configuration: [app], [res], [captcha], [db] and [reserved] must be tables.')

    admin_phrase = app_cfg.get('admin_phrase')
    user_phrase = app_cfg.get('user_phrase')
    if not isinstance(admin_phrase, str) or len(admin_phrase) < MIN_ADMIN_PHRASE_LENGTH:
        raise RuntimeError(
            f'app.admin_phrase must be a string of at least {MIN_ADMIN_PHRASE_LENGTH} characters.')
    if admin_phrase.strip().lower() in WEAK_ADMIN_PHRASES:
        raise RuntimeError(
            'app.admin_phrase is a well-known or placeholder passphrase; choose a unique one.')
    if not isinstance(user_phrase, str):
        raise RuntimeError('app.user_phrase must be a string (empty string = public room).')
    if admin_phrase == user_phrase:
        raise RuntimeError('app.user_phrase and app.admin_phrase must not be identical.')
    if not isinstance(cfg.get('DEBUG'), bool):
        raise RuntimeError('flask.DEBUG must be a boolean (true/false).')
    if not isinstance(app_cfg.get('enable_room_preview'), bool):
        raise RuntimeError('app.enable_room_preview must be a boolean (true/false).')

    _require_int(app_cfg.get('timeout'), 'app.timeout', 1000)
    _require_int(app_cfg.get('auth_fail_limit'), 'app.auth_fail_limit', 1)
    _require_int(app_cfg.get('auth_fail_window'), 'app.auth_fail_window', 1)
    _require_int(res_cfg.get('size_max'), 'res.size_max', 1)
    _require_int(res_cfg.get('max_pending_files'), 'res.max_pending_files', 1)
    _require_int(res_cfg.get('max_pending_mb'), 'res.max_pending_mb', 0)
    if not isinstance(res_cfg.get('path'), str) or not res_cfg['path']:
        raise RuntimeError('res.path must be a non-empty string.')
    if not isinstance(db_cfg.get('path'), str) or not db_cfg['path']:
        raise RuntimeError('db.path must be a non-empty string.')

    for nick, phrase in reserved_cfg.items():
        if not isinstance(nick, str) or not RESERVED_NICK_RE.fullmatch(nick):
            raise RuntimeError(
                f'reserved nickname {nick!r} is invalid: '
                'use 3-16 letters, digits or underscores.')
        if not isinstance(phrase, str) or not phrase:
            raise RuntimeError(
                f'reserved passphrase for {nick!r} must be a non-empty string.')
        if phrase == user_phrase:
            raise RuntimeError(
                f'reserved passphrase for {nick!r} must differ from app.user_phrase, '
                'otherwise anyone with the shared phrase can take the name.')

    captcha_length = captcha_cfg.get('length')
    _require_int(captcha_length, 'captcha.length', 1)
    if captcha_length > 16:
        raise RuntimeError('captcha.length must be <= 16.')
    _require_int(captcha_cfg.get('max_cache'), 'captcha.max_cache', 1)
    _require_int(captcha_cfg.get('expire'), 'captcha.expire', 1)
    options = captcha_cfg.get('options')
    if not isinstance(options, dict) or not any(options.values()):
        raise RuntimeError('captcha.options must enable at least one character set.')

    try:
        app.logger.setLevel(app_cfg['log_level'])
    except (KeyError, TypeError, ValueError) as e:
        raise RuntimeError(f'app.log_level is invalid: {e}') from e


def create_app(config=None) -> tuple[Flask, SocketIO]:
    app = Flask(__name__)

    # Load config. Nested tables must be copied, otherwise deep_update() below
    # mutates CONFIG_DEFAULT and leaks one instance's settings into the next.
    app.config.update(deepcopy(CONFIG_DEFAULT))
    if config is not None:
        if path.isfile(path.abspath(config)):
            with open(path.abspath(config), 'rb') as file:
                try:
                    conf = tomllib.load(file)
                except tomllib.TOMLDecodeError as e:
                    app.logger.critical(
                        f'Initialization failed while parsing config file: {e}')
                    app.logger.warning('Starting YACS without config file')
                else:
                    top = conf.get('flask', None)
                    if top:
                        app.config.update(conf.pop('flask'))
                    deep_update(app.config, conf)
    else:
        app.logger.warning('Starting YACS without config file')

    _validate_config(app)

    if not path.isdir(app.config['res']['path']):
        makedirs(app.config['res']['path'], exist_ok=True)

    # Set pre-calculated values
    app.config.update({'runtime': {}})
    size_max_byte = app.config['res']['size_max'] * 1000000
    pending_mb = app.config['res']['max_pending_mb']
    pending_max_byte = (pending_mb if pending_mb > 0 else
                        app.config['res']['size_max'] * 2) * 1000000
    app.config['runtime']['SIZE_MAX_BYTE'] = size_max_byte
    app.config['runtime']['PENDING_MAX_BYTE'] = pending_max_byte
    options = app.config['captcha']['options']
    app.config['runtime']['challenge_set'] = ['', ascii_lowercase][options['lowercase']] + \
        ['', ascii_uppercase][options['uppercase']] + \
        ['', '0123456789'][options['numbers']]

    # Bound the whole request body (file limit plus multipart overhead).
    app.config['MAX_CONTENT_LENGTH'] = size_max_byte + MAX_UPLOAD_OVERHEAD

    # Prepare the upload staging area and drop files left behind by a crash.
    pending_path = path.join(app.config['res']['path'], PENDING_SUBDIR)
    makedirs(pending_path, exist_ok=True)
    for stale in listdir(pending_path):
        if stale.endswith('.part'):
            try:
                remove(path.join(pending_path, stale))
            except OSError:
                pass

    # The .jinja suffix is not in Flask's default autoescape list, so every
    # template variable must be escaped explicitly.
    app.jinja_env.autoescape = True

    # Configure app instance
    app.logger.setLevel(app.config['app']['log_level'])
    if pending_mb and pending_mb < app.config['res']['size_max']:
        app.logger.warning(
            'res.max_pending_mb is smaller than res.size_max; large uploads will be rejected.')
    if app.config['DEBUG']:
        app.logger.warning('DEBUG mode is enabled; never expose this instance to the public.')
    if app.config['app'].get('enable_room_preview', False):
        app.logger.warning(
            'app.enable_room_preview is enabled: /room-preview grants an admin session '
            'without authentication. Development use only!')
    if app.config['app']['proxy_fix']:
        app.wsgi_app = ProxyFix(app.wsgi_app, x_for=1, x_host=1)

    # Create socket.io instance
    socketio = SocketIO(app)

    # Attach routes
    app.register_blueprint(routes)
    socketio.on_namespace(MessageNamespace('/'))
    app.teardown_appcontext(close_db)

    # Making sure that db is propperly initialized
    with app.app_context():
        init_db(app.config['db']['path'])

    def gc():
        timeout = int(app.config['app']['timeout'] / 1000)
        while True:
            with app.app_context():
                garbage_collect()
            socketio.sleep(timeout)

    socketio.start_background_task(gc)


    return (app, socketio)

@click.group()
def main():
    '''Anonymous Internet Chatroom in Y2K'''
    pass

def _create_app_or_fail(config):
    '''Turn configuration errors into a clean CLI error instead of a traceback.'''
    try:
        return create_app(config)
    except RuntimeError as e:
        raise click.ClickException(str(e)) from e


@main.command()
@click.option('-c', '--config', default=None, help='Path to the config file.')
def start(config):
    '''Starting YACS'''

    # Validate given path
    if config is not None and not path.isfile(config):
        raise click.ClickException('Config file does not exist!')

    (app, socketio) = _create_app_or_fail(config)

    app.logger.info(
        f'YACS is now running on http://{app.config["app"]["ip"]}:{app.config["app"]["port"]}{' with DEBUG MODE ON' if app.config['DEBUG'] else ''}.')

    if app.config['app']['user_phrase'] == '':
        app.logger.warning(
            'app.user_phrase is empty: anyone who can reach this server can join as a guest.')

    socketio.run(
        app,
        host=app.config["app"]["ip"],
        port=app.config["app"]["port"],
        debug=app.config["DEBUG"],
        use_reloader=False,
    )

@main.command()
@click.option('-c', '--config', default=None, help='Path to the config file.')
def gc(config):
    '''Clean not needed resources from disk'''
    (app, _) = _create_app_or_fail(config)
    with app.app_context():
        clean_resources(
            app.config['db']['path'],
            app.config['res']['path'],
        )

@main.command()
@click.option('-c', '--config', default=None, help='Path to the config file.')
def migrate(config):
    '''Migrate your YACServer from 0.3.x to 0.4'''
    (app, _) = _create_app_or_fail(config)
    with app.app_context():
        if migrate_db(app.config['db']['path']):
            click.echo("Database fixed!")
        res_path = path.abspath(app.config['res']['path'])
        for file in [x for x in listdir(res_path) if path.isfile(path.join(res_path, x))]:
            corrected = file.replace('..', '.')
            rename(path.join(res_path, file), path.join(res_path, corrected))
        click.echo("Resource naming fixed!")
