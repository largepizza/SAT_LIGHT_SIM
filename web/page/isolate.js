// A service worker for hosts that cannot send the two headers threads need (GitHub Pages and other plain static hosts):
// it adds them to the page and to its workers. boot.js installs it only where they are missing. Everything else goes
// past it, so the browser keeps the compiled program as for any page.
addEventListener('install', () => skipWaiting());
addEventListener('activate', e => e.waitUntil(clients.claim()));
addEventListener('fetch', e => {
  if (e.request.mode !== 'navigate' && !/worker$/.test(e.request.destination)) return;
  if (/\/again\.html$/.test(new URL(e.request.url).pathname)) return;      // (without them on purpose: web/MOBILE.md)
  e.respondWith(fetch(e.request).then(a => {
    const h = new Headers(a.headers);
    h.set('Cross-Origin-Opener-Policy', 'same-origin');
    h.set('Cross-Origin-Embedder-Policy', 'require-corp');
    return a.type === 'opaqueredirect' ? a : new Response(a.body, { status: a.status, statusText: a.statusText, headers: h });
  }));
});
