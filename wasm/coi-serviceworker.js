/*! Cross-Origin Isolation Service Worker for GitHub Pages (SharedArrayBuffer / WASM64 pthreads). */
if (typeof window === 'undefined') {
  self.addEventListener('install', () => self.skipWaiting());
  self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));

  self.addEventListener('fetch', (event) => {
    const req = event.request;
    if (req.cache === 'only-if-cached' && req.mode !== 'same-origin') {
      return;
    }
    event.respondWith(
      fetch(req)
        .then((response) => {
          if (response.status === 0) {
            return response;
          }
          const headers = new Headers(response.headers);
          headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
          headers.set('Cross-Origin-Opener-Policy', 'same-origin');
          headers.set('Cross-Origin-Resource-Policy', 'cross-origin');
          return new Response(response.body, {
            status: response.status,
            statusText: response.statusText,
            headers,
          });
        })
        .catch((e) => {
          console.error('[coi-sw] fetch error:', e);
          throw e;
        })
    );
  });
} else {
  (() => {
    if (window.crossOriginIsolated) {
      return;
    }
    if (!window.isSecureContext || !('serviceWorker' in navigator)) {
      return;
    }
    const script = document.currentScript;
    const swUrl = (script && script.src) || new URL('../coi-serviceworker.js', window.location.href).href;
    const reloadKey = 'aiwn-coi-reloaded';

    navigator.serviceWorker
      .register(swUrl)
      .then((reg) => {
        const triggerReload = () => {
          if (window.sessionStorage.getItem(reloadKey)) {
            return;
          }
          window.sessionStorage.setItem(reloadKey, '1');
          window.location.reload();
        };
        if (reg.active && !navigator.serviceWorker.controller) {
          triggerReload();
        }
        reg.addEventListener('updatefound', () => {
          const worker = reg.installing;
          if (!worker) return;
          worker.addEventListener('statechange', () => {
            if (worker.state === 'activated' && !window.crossOriginIsolated) {
              triggerReload();
            }
          });
        });
      })
      .catch((err) => {
        console.warn('[coi-sw] registration failed:', err);
      });
  })();
}
