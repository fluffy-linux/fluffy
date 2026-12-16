// Fluffy in the browser: the loader's service worker, sw.js beside its
// index.html (sw/unkernel-page.html; NOTES, "Unkernel in the browser: the
// pin").  The site's sdk/ is the SDK this browser is pinned to: each
// request under it answered with that file of the pinned SDK, fetched
// from its revision on Hugging Face, as JavaScript.
//
// Why: the page imports the SDK, ES modules, and a browser runs a module
// only when its server says it is JavaScript; Hugging Face serves every
// file of a repository as text/plain (and by a redirect to a URL whose
// path isn't the file's, which a module's relative imports would be
// resolved against).  So the SDK is fetched (CORS: any origin may read
// it), not imported, from there, and given to the page from the page's
// own origin, where its relative imports resolve to files of the same
// SDK, and where its workers may start: a page may start a worker only
// from a script of its own origin (a module worker from Hugging Face's
// is refused), and a worker's script and imports come through here too.
//
// What it is pinned to is the page's record (the IndexedDB database
// "fluffy", store "pin", record "seed": its sdk.url, the SDK's directory
// at the pinned revision), read on each request: a pin is made once, by
// the page, before it imports anything from sdk/.  Nothing is kept here:
// the browser's HTTP cache does what it does with Hugging Face's
// answers.  This file is the site's (it changes with the page); what it
// serves never does.
const PIN = "fluffy";
const SDK = new URL("sdk/", self.registration.scope).href;
const TYPES = { js: "text/javascript", mjs: "text/javascript", json: "application/json", wasm: "application/wasm" };

// A new service worker takes over at once, and the pages there are now:
// it does as the old one did.  The page asks for a claim when it finds
// itself without one (its first load, before this was there; or a load
// that bypassed it, Shift+Reload).
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (e) => e.waitUntil(self.clients.claim()));
self.addEventListener("message", (e) => {
	if (e.data === "claim") e.waitUntil(self.clients.claim());
});

self.addEventListener("fetch", (e) => {
	if (e.request.method === "GET" && e.request.url.startsWith(SDK))
		e.respondWith(pinned(new URL(e.request.url).pathname.slice(new URL(SDK).pathname.length)));
});

// The pinned SDK's file at path (its path in the SDK's directory).
async function pinned(path) {
	const pin = await new Promise((ok, fail) => {
		const q = indexedDB.open(PIN, 1);
		q.onupgradeneeded = () => q.result.createObjectStore("pin");
		q.onerror = () => fail(q.error);
		q.onsuccess = () => {
			const db = q.result;
			const g = db.transaction("pin").objectStore("pin").get("seed");
			g.onsuccess = () => { db.close(); ok(g.result); };
			g.onerror = () => { db.close(); fail(g.error); };
		};
	});
	if (!pin) return new Response("sw.js: this browser has no pin yet, so no SDK", { status: 404 });
	const url = new URL(path, pin.sdk.url);
	const r = await fetch(url);
	if (!r.ok) return new Response(`sw.js: ${url}: HTTP ${r.status}`, { status: r.status === 404 ? 404 : 502 });
	const type = TYPES[path.slice(path.lastIndexOf(".") + 1)] ?? r.headers.get("content-type") ?? "application/octet-stream";
	return new Response(r.body, { headers: { "content-type": type } });
}
