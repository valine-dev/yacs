'use strict';

// ==========================================================================
// YACS room client (ES module — no globals, no inline handlers needed)
// ==========================================================================

import { alertDialog, confirmDialog } from './dialog.js';

// ---------- Credentials ----------

const creds = (() => {
    try {
        return JSON.parse(sessionStorage.getItem('yacs.auth'));
    } catch {
        return null;
    }
})();

if (!creds || !creds.nick || !creds.token) {
    sessionStorage.removeItem('yacs.auth');
    window.location.replace('/');
    throw new Error('Not authenticated.');
}

const NICK = creds.nick;

// ---------- State ----------

const state = {
    currentChannel: 0,
    isMuted: false,
    isUploading: false,
    fileBuffer: new Map(),  // filename -> upload uuid
    msgCache: new Map(),    // message id -> rendered element (for ref popups)
    timeout: 5000,          // server liveness timeout in ms (from /api/me)
    heartbeatTimer: null,
    welcomed: false,
};

// ---------- Small helpers ----------

function authHeader() {
    return { Authorization: `Basic ${btoa(`${creds.nick}:${creds.token}`)}` };
}

/**
 * fetch() wrapper that attaches credentials, sends JSON, and bounces back to
 * the login page when the server says our session is gone.
 */
async function apiFetch(path, { method = 'GET', json = undefined } = {}) {
    const headers = { ...authHeader() };
    if (json !== undefined) {
        headers['Content-Type'] = 'application/json';
    }
    const resp = await fetch(path, {
        method,
        headers,
        body: json !== undefined ? JSON.stringify(json) : undefined,
    });
    if (resp.status === 401) {
        sessionStorage.removeItem('yacs.auth');
        window.location.replace('/');
        throw new Error('Session expired.');
    }
    return resp;
}

function playSfx(id) {
    if (state.isMuted) return;
    const el = document.getElementById(id);
    if (!el) return;
    el.currentTime = 0;
    // Autoplay policies may reject the promise before any user interaction.
    el.play().catch(() => { /* ignore */ });
}

function lockIcon() {
    return document.getElementById('tpl_lock_icon').content.cloneNode(true);
}

// ---------- Socket ----------

const socket = io({
    auth: { nick: creds.nick, token: creds.token },
});

function beat() {
    socket.emit('heartbeat', { nick: creds.nick, token: creds.token });
    console.log("Ping")
}

function startHeartbeat() {
    stopHeartbeat();
    // Beat at 3x the required rate: a single beat per timeout window leaves
    // no margin for network jitter or for timers frozen by modal dialogs.
    const interval = Math.max(Math.floor(state.timeout / 3), 500);
    beat();
    state.heartbeatTimer = setInterval(beat, interval);
}

function stopHeartbeat() {
    if (state.heartbeatTimer !== null) {
        clearInterval(state.heartbeatTimer);
        state.heartbeatTimer = null;
    }
}

socket.on('connect', async () => {
    startHeartbeat();
    if (!state.welcomed) {
        playSfx('welcome_sfx');
        state.welcomed = true;
    }
    await refreshChannels();
    let target = state.currentChannel;
    if (!target || !document.getElementById(`clist-${target}`)) {
        const first = document.querySelector('#channel_list > li');
        target = first ? Number(first.dataset.channelId) : 0;
    }
    if (target) {
        // Rejoin after (re)connect so the server re-announces our presence.
        await switchChannel(target, { rejoin: true });
    }
});

socket.on('disconnect', () => {
    stopHeartbeat();
});

socket.on('connect_error', async () => {
    // If our session was garbage-collected server-side, bail out to login.
    try {
        await apiFetch('/api/me');
    } catch { /* apiFetch already redirected */ }
});

socket.on('channel_updated', handleChannelUpdate);

socket.on('joining', (e) => {
    if (e.target === NICK) return;
    playSfx('join_sfx');
    if (document.getElementById(`fellow-${e.target}`)) return;
    const li = document.createElement('li');
    li.id = `fellow-${e.target}`;
    li.textContent = e.target;
    document.getElementById('fellows_list').appendChild(li);
});

socket.on('leaving', (e) => {
    if (e.target === NICK) return;
    playSfx('leave_sfx');
    document.getElementById(`fellow-${e.target}`)?.remove();
});

socket.on('kicked', async () => {
    sessionStorage.removeItem('yacs.auth');
    stopHeartbeat();
    await alertDialog("You're kicked out :(", 'Kicked');
    window.location.replace('/');
});

socket.on('msg_deliver', async (msg) => {
    const msgbox = document.getElementById('msgbox');
    const rendered = await renderMessage(msg);
    msgbox.appendChild(rendered);
    msgbox.scrollTop = msgbox.scrollHeight;
    playSfx(msg.author === NICK ? 'send_sfx' : 'msg_sfx');
});

socket.on('msg_delete', (json) => {
    document.getElementById(`rendered-msg-${json.id}`)?.remove();
    state.msgCache.delete(Number(json.id));
});

// ---------- Channels ----------

async function refreshChannels() {
    const resp = await apiFetch('/channels');
    if (!resp.ok) return;
    const channels = await resp.json();

    const clist = document.getElementById('channel_list');
    clist.replaceChildren();
    for (const c of channels) {
        const li = document.createElement('li');
        li.id = `clist-${c.id}`;
        li.dataset.channelId = c.id;
        li.classList.add('channel-entry');
        li.append(`[${c.id}] `);
        if (c.is_admin) li.appendChild(lockIcon());
        li.append(` ${c.name}`); // text node — never parsed as HTML
        li.addEventListener('click', () => switchChannel(c.id));
        clist.appendChild(li);
    }
}

/** Rebuild the channel list; keep selection if possible, else fall back. */
async function handleChannelUpdate() {
    await refreshChannels();
    const current = document.getElementById(`clist-${state.currentChannel}`);
    if (current) {
        current.classList.add('cselected');
        return;
    }
    const first = document.querySelector('#channel_list > li');
    if (first) {
        await switchChannel(Number(first.dataset.channelId));
    } else {
        state.currentChannel = 0;
        document.getElementById('msgbox').replaceChildren();
        document.getElementById('fellows_list').replaceChildren();
    }
}

async function switchChannel(channelId, { rejoin = false } = {}) {
    const entry = document.getElementById(`clist-${channelId}`);
    if (!entry) return;

    document.getElementById(`clist-${state.currentChannel}`)?.classList.remove('cselected');
    entry.classList.add('cselected');
    state.currentChannel = channelId;

    socket.emit('sw_channel', {
        to: channelId,
        nick: creds.nick,
        token: creds.token,
        rejoin,
    });

    const msgbox = document.getElementById('msgbox');
    msgbox.replaceChildren();
    state.msgCache.clear();
    await loadMore();
    await refreshFellows();
    msgbox.scrollTop = msgbox.scrollHeight;
}

async function refreshFellows() {
    const list = document.getElementById('fellows_list');
    list.replaceChildren();
    const resp = await apiFetch('/fellows');
    if (!resp.ok) return;
    const { fellows } = await resp.json();
    for (const fellow of fellows) {
        const li = document.createElement('li');
        li.id = `fellow-${fellow}`;
        li.textContent = fellow;
        list.appendChild(li);
    }
}

// ---------- Messages ----------

async function loadMore(count = 15) {
    if (!state.currentChannel) return;
    const msgbox = document.getElementById('msgbox');
    const btn = document.getElementById('load_more');
    btn.disabled = true;
    try {
        const resp = await apiFetch(
            `/messages/${state.currentChannel}?count=${count}&offset=${msgbox.childElementCount}`
        );
        if (!resp.ok) return;
        const messages = await resp.json();
        // Keep the viewport anchored when prepending history.
        const prevHeight = msgbox.scrollHeight;
        for (const msg of messages) {
            const rendered = await renderMessage(msg);
            msgbox.insertBefore(rendered, msgbox.firstChild);
        }
        msgbox.scrollTop += msgbox.scrollHeight - prevHeight;
    } finally {
        btn.disabled = false;
    }
}

async function renderMessage(msg) {
    const container = document.createElement('p');
    container.id = `rendered-msg-${msg.id}`;

    const author = document.createElement('span');
    author.className = 'msg-author';
    author.textContent = msg.author;

    const header = document.createElement('span');
    header.textContent = ` at ${msg.datetime} > ${msg.id}`;

    // The body is BBCode rendered server-side into HTML; the library escapes
    // raw HTML and CSP blocks any inline handlers, so assigning innerHTML of
    // this trusted payload is acceptable. Everything else uses text nodes.
    const body = document.createElement('span');
    body.className = 'msg-body';
    body.innerHTML = msg.body;

    container.append(author, header, document.createElement('br'), body);

    const attachments = await renderAttachments(msg.attachments ?? []);
    if (attachments.length > 0) {
        container.appendChild(document.createElement('br'));
        for (const el of attachments) container.appendChild(el);
    }
    return container;
}

async function renderAttachments(ids) {
    const elements = [];
    for (const id of ids) {
        let meta;
        try {
            const resp = await fetch(`/resource_meta/${encodeURIComponent(id)}`);
            if (!resp.ok) continue;
            meta = await resp.json();
        } catch {
            continue;
        }
        let el;
        if (meta.mime.startsWith('image')) {
            el = document.createElement('img');
            el.className = 'msg-attachment-img';
            el.src = `/resource/${encodeURIComponent(id)}`;
            el.alt = meta.filename;
        } else if (meta.mime.startsWith('video')) {
            el = document.createElement('video');
            el.controls = true;
            el.width = 200;
            el.volume = 0;
            const source = document.createElement('source');
            source.type = meta.mime;
            source.src = `/resource/${encodeURIComponent(id)}`;
            el.appendChild(source);
        } else {
            el = document.createElement('a');
            el.href = `/resource/${encodeURIComponent(id)}`;
            el.target = '_blank';
            el.rel = 'noopener';
            el.textContent = `Download ${meta.filename}`;
        }
        elements.push(el);
    }
    return elements;
}

async function getMessage(id) {
    const resp = await apiFetch(`/message/${id}`);
    if (!resp.ok) return null;
    return resp.json();
}

// ---------- Reference popups (event delegation, works for old & new markup) ----------

function refIdOf(el) {
    if (el.dataset.ref) return Number(el.dataset.ref);
    const legacy = /^ref-(\d+)$/.exec(el.id); // messages rendered before the refactor
    return legacy ? Number(legacy[1]) : null;
}

async function showRef(refEl) {
    const id = refIdOf(refEl);
    if (id === null) return;
    if (refEl.querySelector('.ref-popup')) return; // already open

    const box = document.createElement('div');
    box.className = 'ref-popup';
    box.textContent = 'Loading...';
    refEl.appendChild(box);

    let rendered = state.msgCache.get(id);
    if (!rendered) {
        const msg = await getMessage(id);
        if (!msg) {
            box.textContent = 'Message unavailable.';
            return;
        }
        rendered = await renderMessage(msg);
        rendered.removeAttribute('id'); // avoid duplicate ids with the msgbox copy
        rendered.style.margin = '0';
        state.msgCache.set(id, rendered);
    }
    if (!refEl.contains(box)) return; // hovered away while loading
    box.replaceChildren(rendered);

    const r1 = box.getBoundingClientRect();
    const r2 = document.getElementById('msgbox').getBoundingClientRect();
    box.classList.toggle('flip', r1.bottom > r2.bottom);
}

function hideRef(refEl) {
    refEl.querySelector('.ref-popup')?.remove();
}

function bindRefPopups() {
    const msgbox = document.getElementById('msgbox');
    // relatedTarget containment gives us mouseenter/mouseleave semantics
    // through bubbling mouseover/mouseout events.
    msgbox.addEventListener('mouseover', (ev) => {
        const ref = ev.target.closest('.reference');
        if (ref && !ref.contains(ev.relatedTarget)) showRef(ref);
    });
    msgbox.addEventListener('mouseout', (ev) => {
        const ref = ev.target.closest('.reference');
        if (ref && !ref.contains(ev.relatedTarget)) hideRef(ref);
    });
}

// ---------- Sending ----------

async function sendMessage() {
    const editor = document.getElementById('editor');
    const body = editor.value;
    if (body.trim() === '') {
        await alertDialog("Message shouldn't be empty!");
        return;
    }
    // Submit all pending attachments first.
    const attachments = [];
    for (const [fname, uuid] of Array.from(state.fileBuffer)) {
        const resp = await apiFetch(
            `/submit_upload?submit=${encodeURIComponent(uuid)}`,
            { method: 'POST' }
        );
        if (resp.ok) {
            attachments.push(uuid);
            document.getElementById(uuid)?.remove();
            state.fileBuffer.delete(fname);
        }
    }
    socket.emit('msg_send', {
        author: creds.nick,
        token: creds.token,
        body,
        attachments,
    });
    editor.value = '';
    editor.focus();
}

// ---------- Composer helpers ----------

function insertAtCursor(editor, text) {
    const start = editor.selectionStart ?? editor.value.length;
    const end = editor.selectionEnd ?? start;
    editor.value = editor.value.slice(0, start) + text + editor.value.slice(end);
    editor.selectionStart = editor.selectionEnd = start + text.length;
    editor.focus();
}

function onEmoteSelect(ev) {
    const select = ev.target;
    if (select.selectedIndex > 0) {
        insertAtCursor(document.getElementById('editor'), select.value);
    }
    select.selectedIndex = 0;
}

function onTagSelect(ev) {
    const select = ev.target;
    const tag = select.selectedOptions[0]?.dataset.tag;
    if (tag) {
        const editor = document.getElementById('editor');
        const start = editor.selectionStart;
        const end = editor.selectionEnd;
        editor.value =
            editor.value.slice(0, start) +
            `[${tag}]` +
            editor.value.slice(start, end) +
            `[/${tag}]` +
            editor.value.slice(end);
        editor.selectionStart = start + tag.length + 2;
        editor.selectionEnd = end + tag.length + 2;
        editor.focus();
    }
    select.selectedIndex = 0;
}

// ---------- Sound toggle ----------

function switchMute() {
    state.isMuted = !state.isMuted;
    if (state.isMuted) {
        document.getElementById('icon_sound_on').style.display = "none"
        document.getElementById('icon_sound_off').style.display = ""
    } else {
        document.getElementById('icon_sound_on').style.display = ""
        document.getElementById('icon_sound_off').style.display = "none"
    }
}

// ---------- Attachments ----------

function uploadFile(file) {
    return new Promise((resolve) => {
        const data = new FormData();
        data.append('file', file);
        const xhr = new XMLHttpRequest();
        xhr.open('POST', '/cache_upload');
        xhr.setRequestHeader('Authorization', authHeader().Authorization);
        xhr.upload.addEventListener('progress', (event) => {
            if (event.lengthComputable) {
                const bar = document.getElementById('upload_progress');
                if (bar) bar.style.width = `${(event.loaded / event.total) * 100}%`;
            }
        });
        xhr.addEventListener('load', () => resolve(xhr));
        xhr.addEventListener('error', () => resolve(xhr));
        xhr.send(data);
    });
}

async function startUpload(file) {
    if (state.isUploading) {
        await alertDialog("Please wait till the current file's uploaded!");
        return;
    }
    const indicator = document.getElementById('upload_indicator');
    const label = document.createElement('p');
    label.textContent = `Uploading ${file.name}...`;
    const track = document.createElement('div');
    track.className = 'progress-indicator segmented upload-track';
    const bar = document.createElement('span');
    bar.id = 'upload_progress';
    bar.className = 'progress-indicator-bar';
    bar.style.width = '0%';
    track.appendChild(bar);
    indicator.replaceChildren(label, track);

    state.isUploading = true;
    try {
        const xhr = await uploadFile(file);
        if (xhr.status === 200) {
            const { uuid } = JSON.parse(xhr.responseText);
            state.fileBuffer.set(file.name, uuid);
            const option = document.createElement('option');
            option.id = uuid;
            option.textContent = file.name;
            document.getElementById('attachment_list').appendChild(option);
            playSfx('file_sfx');
            await alertDialog(`${file.name} Uploaded!`);
        } else {
            await alertDialog(`${file.name} Failed to upload!`);
        }
    } finally {
        state.isUploading = false;
        indicator.replaceChildren();
    }
}

async function onAttachmentSelect(ev) {
    const select = ev.target;
    const fname = select.value;
    select.selectedIndex = 0;
    if (!state.fileBuffer.has(fname)) return;
    if (!(await confirmDialog(`Are you deleting ${fname} ?`))) return;
    const uuid = state.fileBuffer.get(fname);
    const resp = await apiFetch(
        `/submit_upload?recall=${encodeURIComponent(uuid)}`,
        { method: 'POST' }
    );
    if (resp.ok) {
        document.getElementById(uuid)?.remove();
        state.fileBuffer.delete(fname);
        await alertDialog(`${fname} deleted!`);
    }
}

// ---------- Init ----------

function bindControls() {
    document.getElementById('mute_switch').addEventListener('click', switchMute);
    document.getElementById('load_more').addEventListener('click', () => loadMore());
    document.getElementById('btn_refresh_channels').addEventListener('click', handleChannelUpdate);
    document.getElementById('emotes').addEventListener('change', onEmoteSelect);
    document.getElementById('tags').addEventListener('change', onTagSelect);
    document.getElementById('attachment_list').addEventListener('change', onAttachmentSelect);
    document.getElementById('btn_upload').addEventListener('click', () => {
        document.getElementById('attachment').click();
    });
    document.getElementById('attachment').addEventListener('change', async (ev) => {
        const file = ev.target.files[0];
        if (!file) return;
        if (!(await confirmDialog(`Is ${file.name} going to be uploaded?`))) {
            ev.target.value = '';
            return;
        }
        startUpload(file).finally(() => { ev.target.value = ''; });
    });
    document.getElementById('btn_send').addEventListener('click', sendMessage);

    const editor = document.getElementById('editor');
    editor.addEventListener('keydown', (event) => {
        if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
            event.preventDefault();
            sendMessage();
        }
    });

    document.addEventListener('keydown', (event) => {
        if (event.key === 'F1') {
            window.open(
                'https://github.com/valine-dev/yacs/blob/main/docs/manual.md',
                '_blank'
            )?.focus();
        }
    });

    bindRefPopups();
}

async function init() {
    const resp = await apiFetch('/api/me');
    if (!resp.ok) {
        window.location.replace('/');
        return;
    }
    const me = await resp.json();
    state.timeout = Number(me.timeout) || 5000;
    // The socket may have connected before /api/me answered; restart the
    // heartbeat so its interval is derived from the real server timeout.
    startHeartbeat();

    document.getElementById('welcome_title').textContent = `Welcome! ${me.nick}`;
    bindControls();

    if (me.is_admin) {
        const admin = await import('./admin.js');
        admin.init({ socket, apiFetch, state });
    }
}

init();
