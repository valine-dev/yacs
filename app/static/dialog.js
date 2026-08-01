'use strict';

// ==========================================================================
// YACS modal dialogs — Promise-based, Win98-styled, NON-blocking
// ==========================================================================
// Unlike window.alert/confirm/prompt, these dialogs never freeze the event
// loop: the heartbeat timer, socket events and sounds keep running while a
// dialog is open, so reading a prompt at leisure can no longer get the user
// kicked by the server GC. Dialogs are serialized through a queue so they
// appear one at a time, mirroring native dialog semantics.
//
// All three return Promises:
//   alertDialog(message)               -> resolved (undefined) on OK / Esc / X
//   confirmDialog(message)             -> true on OK, false on Cancel / Esc / X
//   promptDialog(message, defaultValue)-> input text on OK, null on Cancel / Esc / X

// ---------- Queue ----------

let chain = Promise.resolve();

/** Run `show` after every previously queued dialog has been dismissed. */
function enqueue(show) {
    const result = chain.then(show);
    // Dialogs never reject; keep the chain alive regardless.
    chain = result.catch(() => { });
    return result;
}

// ---------- Core ----------

const INPUT_VALUE = Symbol('input-value');

function buildDialog({ title, message, inputDefault = null, buttons, cancelValue }) {
    return new Promise((resolve) => {
        const previousFocus = document.activeElement;

        // Overlay swallows clicks so the page underneath stays inert.
        const overlay = document.createElement('div');
        overlay.className = 'dialog-overlay';

        const win = document.createElement('div');
        win.className = 'window dialog';
        win.setAttribute('role', 'dialog');
        win.setAttribute('aria-modal', 'true');
        win.setAttribute('aria-label', title);

        const titleBar = document.createElement('div');
        titleBar.className = 'title-bar';
        const titleText = document.createElement('div');
        titleText.className = 'title-bar-text';
        titleText.textContent = title;
        const controls = document.createElement('div');
        controls.className = 'title-bar-controls';
        const closeButton = document.createElement('button');
        closeButton.type = 'button';
        closeButton.setAttribute('aria-label', 'Close');
        controls.appendChild(closeButton);
        titleBar.append(titleText, controls);

        const body = document.createElement('div');
        body.className = 'window-body';

        const text = document.createElement('p');
        text.className = 'dialog-message';
        text.textContent = message; // text node — never parsed as HTML
        body.appendChild(text);

        let input = null;
        if (inputDefault !== null) {
            const row = document.createElement('div');
            row.className = 'field-row-stacked';
            input = document.createElement('input');
            input.type = 'text';
            input.value = inputDefault;
            row.appendChild(input);
            body.appendChild(row);
        }

        const buttonRow = document.createElement('section');
        buttonRow.className = 'field-row dialog-buttons';
        body.appendChild(buttonRow);

        const focusables = [];
        if (input !== null) focusables.push(input);

        function finish(value) {
            document.removeEventListener('keydown', onKeydown, true);
            overlay.remove();
            if (previousFocus instanceof HTMLElement && document.contains(previousFocus)) {
                previousFocus.focus();
            }
            resolve(value);
        }

        function onKeydown(ev) {
            if (ev.key === 'Escape') {
                ev.preventDefault();
                ev.stopPropagation();
                finish(cancelValue);
                return;
            }
            if (ev.key === 'Enter' && input !== null && ev.target === input) {
                ev.preventDefault();
                finish(input.value);
                return;
            }
            if (ev.key === 'Tab') {
                // Keep focus cycling inside the dialog.
                const idx = focusables.indexOf(document.activeElement);
                const step = ev.shiftKey ? -1 : 1;
                const next = focusables[(idx + step + focusables.length) % focusables.length];
                ev.preventDefault();
                next.focus();
            }
        }

        let primaryButton = null;
        for (const spec of buttons) {
            const btn = document.createElement('button');
            btn.type = 'button';
            btn.textContent = spec.label;
            btn.addEventListener('click', () => {
                finish(spec.value === INPUT_VALUE ? input.value : spec.value);
            });
            if (spec.primary) {
                btn.classList.add('default');
                primaryButton = btn;
            }
            buttonRow.appendChild(btn);
            focusables.push(btn);
        }

        closeButton.addEventListener('click', () => finish(cancelValue));
        focusables.push(closeButton);

        document.addEventListener('keydown', onKeydown, true);
        win.append(titleBar, body);
        overlay.appendChild(win);
        document.body.appendChild(overlay);
        (input ?? primaryButton ?? closeButton).focus();
    });
}

// ---------- Public API ----------

export function alertDialog(message, title = 'YACS') {
    return enqueue(() => buildDialog({
        title,
        message,
        buttons: [{ label: 'OK', value: undefined, primary: true }],
        cancelValue: undefined,
    }));
}

export function confirmDialog(message, title = 'YACS') {
    return enqueue(() => buildDialog({
        title,
        message,
        buttons: [
            { label: 'OK', value: true, primary: true },
            { label: 'Cancel', value: false },
        ],
        cancelValue: false,
    }));
}

export function promptDialog(message, defaultValue = '', title = 'YACS') {
    return enqueue(() => buildDialog({
        title,
        message,
        inputDefault: defaultValue,
        buttons: [
            { label: 'OK', value: INPUT_VALUE, primary: true },
            { label: 'Cancel', value: null },
        ],
        cancelValue: null,
    }));
}
