'use strict';

// Credential handoff page: the server rendered our nick/token into
// data-attributes (never into the URL). Persist them to sessionStorage and
// move on to the room. If anything is missing, go back to the login page.
(() => {
    const { nick, token } = document.body.dataset;
    if (nick && token) {
        sessionStorage.setItem('yacs.auth', JSON.stringify({ nick, token }));
        window.location.replace('/room');
    } else {
        window.location.replace('/');
    }
})();
