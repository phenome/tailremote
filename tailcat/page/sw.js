// Gets the app's files from the page, which holds the tunnel to the host.
self.addEventListener('install', () => skipWaiting());
self.addEventListener('activate', (event) => event.waitUntil(clients.claim()));
self.addEventListener('fetch', (event) => {
  const { pathname, search, origin } = new URL(event.request.url);
  if (event.request.mode === 'navigate' || origin !== location.origin || pathname.startsWith(new URL(registration.scope).pathname)) return;
  event.respondWith((async () => {
    const page = await clients.get(event.clientId);
    if (!page) return Response.error();
    const { port1, port2 } = new MessageChannel();
    const reply = new Promise((resolve) => { port1.onmessage = resolve; });
    page.postMessage(pathname + search, [port2]);
    const { data } = await reply;
    return data ? new Response(data.body, data) : Response.error();
  })());
});
