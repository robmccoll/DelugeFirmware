/*! Minimal COOP/COEP Service Worker for SharedArrayBuffer on static hosts (e.g. GitHub Pages). */
if (typeof window === "undefined") {
  self.addEventListener("install", () => self.skipWaiting());
  self.addEventListener("activate", (event) => event.waitUntil(self.clients.claim()));

  self.addEventListener("fetch", (event) => {
    const req = event.request;
    if (req.cache === "only-if-cached" && req.mode !== "same-origin") {
      return;
    }
    event.respondWith(
      fetch(req)
        .then((res) => {
          if (res.status === 0) return res;
          const headers = new Headers(res.headers);
          headers.set("Cross-Origin-Embedder-Policy", "require-corp");
          headers.set("Cross-Origin-Opener-Policy", "same-origin");
          headers.set("Cross-Origin-Resource-Policy", "cross-origin");
          return new Response(res.body, {
            status: res.status,
            statusText: res.statusText,
            headers,
          });
        })
        .catch((err) => {
          console.error("COI service worker fetch failed:", err);
          throw err;
        })
    );
  });
} else if (!window.crossOriginIsolated && "serviceWorker" in navigator && window.isSecureContext) {
  const swUrl = document.currentScript ? document.currentScript.src : "coi-serviceworker.js";
  navigator.serviceWorker
    .register(swUrl)
    .then((reg) => {
      if (reg.active && !navigator.serviceWorker.controller) {
        window.location.reload();
        return;
      }
      reg.addEventListener("updatefound", () => {
        const nw = reg.installing;
        if (!nw) return;
        nw.addEventListener("statechange", () => {
          if (nw.state === "activated" && !window.crossOriginIsolated) {
            window.location.reload();
          }
        });
      });
    })
    .catch((err) => console.error("COI service worker registration failed:", err));
}
