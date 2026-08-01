'use strict';

// ==========================================================================
// YACS admin controls (ES module, loaded on demand by room.js for admins)
// ==========================================================================

import { alertDialog, confirmDialog, promptDialog } from './dialog.js';

let socket = null;
let apiFetch = null;

export function init(ctx) {
    socket = ctx.socket;
    apiFetch = ctx.apiFetch;

    // The shell renders admin controls hidden; the server enforces
    // authorization on every admin API regardless of button visibility.
    for (const el of document.querySelectorAll('.admin-only')) {
        el.hidden = false;
    }

    document.getElementById('btn_new_chan').addEventListener('click', newChan);
    document.getElementById('btn_del_chan').addEventListener('click', delChan);
    document.getElementById('btn_re_chan').addEventListener('click', reChan);
    document.getElementById('btn_sw_chan').addEventListener('click', swChan);
    document.getElementById('btn_del_msg').addEventListener('click', delMsg);
    document.getElementById('btn_del_res').addEventListener('click', delRes);
    document.getElementById('btn_del_user').addEventListener('click', delUser);
}

/** Ask for a numeric id; returns null when cancelled or invalid. */
async function promptId(message) {
    const raw = await promptDialog(message);
    if (raw === null) return null;
    const id = Number(raw);
    if (!Number.isInteger(id) || id <= 0) {
        await alertDialog('Invalid ID.', 'Error');
        return null;
    }
    return id;
}

/** Ask for a non-empty string; returns null when cancelled or blank. */
async function promptText(message) {
    const raw = await promptDialog(message);
    if (raw === null || raw.trim() === '') return null;
    return raw.trim();
}

async function report(resp, successText) {
    if (resp.ok) {
        await alertDialog(successText);
        return true;
    }
    await alertDialog('Action failed.', 'Error');
    return false;
}

function notifyChannelUpdate() {
    socket.emit('updating_channel');
}

async function newChan() {
    const name = await promptText("New channel's name");
    if (name === null) return;
    const resp = await apiFetch('/channel', { method: 'POST', json: { name } });
    if (await report(resp, 'Channel Created!')) notifyChannelUpdate();
}

async function delChan() {
    const id = await promptId('Channel ID');
    if (id === null) return;
    if (!(await confirmDialog(`Is channel ${id} going to be deleted?`))) return;
    const resp = await apiFetch('/channel', { method: 'DELETE', json: { id } });
    if (await report(resp, 'Channel deleted!')) notifyChannelUpdate();
}

async function swChan() {
    const id = await promptId("Channel's id");
    if (id === null) return;
    const resp = await apiFetch('/channel', { method: 'PUT', json: { sw_priv: id } });
    if (await report(resp, 'Channel Updated!')) notifyChannelUpdate();
}

async function reChan() {
    const id = await promptId("Channel's id");
    if (id === null) return;
    const name = await promptText("Channel's new name");
    if (name === null) return;
    const resp = await apiFetch('/channel', { method: 'PUT', json: { id, name } });
    if (await report(resp, 'Channel Updated!')) notifyChannelUpdate();
}

async function delUser() {
    const name = await promptText("User's name");
    if (name === null) return;
    if (!(await confirmDialog(`Is user ${name} going to be deleted?`))) return;
    const resp = await apiFetch(`/online/${encodeURIComponent(name)}`, { method: 'DELETE' });
    await report(resp, 'User kicked.');
}

async function delRes() {
    const id = await promptText("Resource's id");
    if (id === null) return;
    if (!(await confirmDialog(`Is resource ${id} going to be deleted?`))) return;
    const resp = await apiFetch(`/resource/${encodeURIComponent(id)}`, { method: 'DELETE' });
    await report(resp, 'Resource deleted.');
}

async function delMsg() {
    const id = await promptId("Message's id");
    if (id === null) return;
    if (!(await confirmDialog(`Is message ${id} going to be deleted?`))) return;
    const resp = await apiFetch(`/message/${id}`, { method: 'DELETE' });
    await report(resp, 'Message Deleted.');
}
