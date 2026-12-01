"use strict";

// 仅在本站项目目录作用域内补齐线程所需响应头，不缓存地图或替换第三方请求。
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (event) => event.waitUntil(self.clients.claim()));
self.addEventListener("fetch", (event) => {
    const request = event.request;
    if (new URL(request.url).origin !== self.location.origin
        || (request.cache === "only-if-cached" && request.mode !== "same-origin"))
    {
        return;
    }
    event.respondWith((async () => {
        const response = await fetch(request);
        if (response.status === 0)
        {
            return response;
        }
        const headers = new Headers(response.headers);
        headers.set("Cross-Origin-Opener-Policy", "same-origin");
        headers.set("Cross-Origin-Embedder-Policy", "require-corp");
        headers.set("Cross-Origin-Resource-Policy", "same-origin");
        return new Response(response.body, { status: response.status, statusText: response.statusText, headers });
    })());
});
