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
// the page, before it imports anything from sdk/.  This file is the
// site's (it changes with the page); what it serves never does.
//
// And every pinned file is kept here, in the cache CACHE, once fetched,
// by its name (the user, 2026-12-16: "should have always been cached
// because they're immutable"; "you should know by file name/URL because
// they should be unique and serve the same content forever"): each is
// named by its content's sha256 (seed-<sha256>.btrfs,
// vmlinux32-<sha256>.wasm, data-<sha256>..., sdk-<sha256>/...,
// ci/unkernel-publish), so a copy is never stale, whichever revision's
// URL it came by.  The browser's HTTP cache can't keep them:
// Hugging Face answers each by a redirect to a CDN URL signed anew each
// time, a new cache entry each time, so every load fetched the kernel
// (11 MB) and the SDK again, and the seed's blocks (28 MB by the time of
// the login prompt), one Range request after another while the guest
// waited: most of the boot, on a phone's network.  The seed is read
// lazily by the SDK (HttpBase: Range requests, the ETag of its first
// held to by every later one); it is kept as CHUNK-sized pieces, each
// fetched once, and each request answered from them as the server would
// (206, Content-Range, the server's ETag).  The kernel, the data disk's
// template and the SDK's files are kept whole.  The page deletes the
// ones its pin doesn't name (a pin made anew, after a Factory reset).
const PIN = "fluffy";
const SDK = new URL("sdk/", self.registration.scope).href;
const TYPES = { js: "text/javascript", mjs: "text/javascript", json: "application/json", wasm: "application/wasm" };
const CACHE = "fluffy-pinned";
// A pinned file of the images: its name (and, in the SDK's directory, its
// path there), which names its content: the name it is kept by, under
// KEPT (a URL of this site's, never fetched).
const NAMED = /^https:\/\/huggingface\.co\/datasets\/fluffy-linux\/images\/resolve\/[^/]+\/(?:[^?#]*\/)?([a-z0-9]+-[0-9a-f]{64}(?:[./][^?#]*)?)$/;
const KEPT = new URL("pinned/", self.registration.scope).href;
const keyOf = (url) => { const m = NAMED.exec(url); return m ? KEPT + m[1] : null; };
// The seed's pieces: 1 MiB, a multiple of the SDK's 256 KiB chunks, so
// that a range it asks for is a few pieces, each a cache entry.
const CHUNK = 1024 * 1024;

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
	if (e.request.method !== "GET") return;
	if (e.request.url.startsWith(SDK))
		e.respondWith(pinned(new URL(e.request.url).pathname.slice(new URL(SDK).pathname.length)));
	else {
		// (The file itself, whatever the query: the SDK asks for the
		// seed's blocks as ?kwb=N, one HTTP cache entry each.)
		const u = new URL(e.request.url);
		const file = u.origin + u.pathname;
		const key = keyOf(file);
		if (!key) return;
		const range = e.request.headers.get("range");
		e.respondWith(range ? ranged(file, key, range) : kept(file, key));
	}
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
	const url = new URL(path, pin.sdk.url).href;
	const key = keyOf(url);
	const r = key ? await kept(url, key) : await fetch(url);
	if (!r.ok) return new Response(`sw.js: ${url}: HTTP ${r.status}`, { status: r.status === 404 ? 404 : 502 });
	const type = TYPES[path.slice(path.lastIndexOf(".") + 1)] ?? r.headers.get("content-type") ?? "application/octet-stream";
	return new Response(r.body, { headers: { "content-type": type } });
}

// The pinned file at url, whole: CACHE's copy (by key, its name), else
// fetched and kept.  Only a 200 is kept: an error is answered and asked
// again next time.
async function kept(url, key) {
	const cache = await caches.open(CACHE);
	const hit = await cache.match(key);
	if (hit) return hit;
	const r = await fetch(url, { cache: "no-store" });
	if (r.status !== 200) return r;
	const headers = { "content-type": r.headers.get("content-type") ?? "application/octet-stream" };
	const body = await r.arrayBuffer();
	await cache.put(key, new Response(body, { headers }));
	return new Response(body, { headers });
}

// The bytes `range` names (one "bytes=A-B" or "bytes=A-") of the seed at
// url, answered as Hugging Face answers it, from CACHE's pieces; the
// pieces it lacks fetched (each run of them in one Range request) and
// kept, by its key (key?piece=N).  Its size and ETag are kept with them
// (key?meta) from the
// first answer: the SDK holds every range to that ETag.  Anything else
// (another form of range, an answer that isn't the range asked for)
// goes to the network as it is, and nothing of it is kept.
const flight = new Map(); // "url#piece" -> its bytes, while fetched
async function ranged(url, key, range) {
	const m = /^bytes=(\d+)-(\d*)$/.exec(range);
	if (!m) return fetch(url, { headers: { range }, cache: "no-store" });
	const cache = await caches.open(CACHE);
	const metaKey = `${key}?meta`;
	let meta = await cache.match(metaKey).then((r) => r?.json());
	const start = Number(m[1]);
	let end = m[2] === "" ? Infinity : Number(m[2]) + 1; // exclusive
	if (meta) {
		end = Math.min(end, meta.size);
		if (start >= meta.size) return new Response(null, { status: 416, headers: { "content-range": `bytes */${meta.size}` } });
	}
	const p0 = Math.floor(start / CHUNK);
	const p1 = Math.ceil((end === Infinity ? start + 1 : end) / CHUNK);
	// Each piece: CACHE's, one being fetched, or part of a run fetched here.
	const pieces = [];
	let run = null;
	const runs = [];
	for (let p = p0; p < p1; p++) {
		const busy = `${key}#${p}`;
		let got = flight.get(busy);
		if (!got) {
			const hit = await cache.match(`${key}?piece=${p}`);
			if (hit) got = hit.arrayBuffer().then((b) => new Uint8Array(b));
		}
		if (got) {
			run = null;
			pieces.push(got);
			continue;
		}
		if (!run) runs.push(run = { from: p, to: p, done: [] });
		run.to = p + 1;
		const piece = new Promise((ok, fail) => run.done.push({ ok, fail }));
		piece.catch(() => {});
		flight.set(busy, piece);
		pieces.push(piece);
	}
	for (const r of runs) void fetchRun(cache, url, key, r, metaKey);
	let bytes;
	try {
		bytes = await Promise.all(pieces);
	} catch {
		return fetch(url, { headers: { range }, cache: "no-store" });
	}
	meta ??= await cache.match(metaKey).then((r) => r?.json());
	if (!meta) return fetch(url, { headers: { range }, cache: "no-store" });
	end = Math.min(end, meta.size);
	const body = new Uint8Array(end - start);
	for (let i = 0, p = p0; i < bytes.length; i++, p++) {
		const at = p * CHUNK;
		const a = Math.max(start, at), b = Math.min(end, at + bytes[i].length);
		if (b > a) body.set(bytes[i].subarray(a - at, b - at), a - start);
	}
	return new Response(body, { status: 206, headers: {
		"content-type": "application/octet-stream",
		"content-range": `bytes ${start}-${end - 1}/${meta.size}`,
		"accept-ranges": "bytes",
		...(meta.etag ? { etag: meta.etag } : {}),
	} });
}

// The pieces [r.from, r.to) of the seed at url (kept by key), in one Range request:
// each settled in r.done, and kept, with the seed's size and ETag the
// first time.  An answer that isn't that range fails them (the requests
// waiting for them go to the network as they are).
async function fetchRun(cache, url, key, r, metaKey) {
	const settle = (f) => { for (let p = r.from; p < r.to; p++) flight.delete(`${key}#${p}`); r.done.forEach(f); };
	try {
		const res = await fetch(url, { headers: { range: `bytes=${r.from * CHUNK}-${r.to * CHUNK - 1}` }, cache: "no-store" });
		const cr = /^bytes (\d+)-(\d+)\/(\d+)$/.exec(res.headers.get("content-range") ?? "");
		if (res.status !== 206 || !cr || Number(cr[1]) !== r.from * CHUNK) throw new Error(`HTTP ${res.status}`);
		const size = Number(cr[3]), etag = res.headers.get("etag") ?? "";
		const all = new Uint8Array(await res.arrayBuffer());
		if (all.length !== Math.min(r.to * CHUNK, size) - r.from * CHUNK) throw new Error("short answer");
		const meta = await cache.match(metaKey).then((m) => m?.json());
		if (meta && (meta.size !== size || meta.etag !== etag)) throw new Error("the seed changed");
		if (!meta) await cache.put(metaKey, new Response(JSON.stringify({ size, etag })));
		const out = [];
		for (let p = r.from; p < r.to; p++) {
			const piece = all.slice((p - r.from) * CHUNK, Math.min((p - r.from + 1) * CHUNK, all.length));
			out.push(piece);
			await cache.put(`${key}?piece=${p}`, new Response(piece));
		}
		settle((d, i) => d.ok(out[i]));
	} catch (e) {
		settle((d) => d.fail(e));
	}
}
