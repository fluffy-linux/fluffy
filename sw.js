// Fluffy in the browser: the loader's service worker, sw.js beside its
// index.html (NOTES, "Unkernel in the browser: the pin").  The site's sdk/
// is the SDK this browser is pinned to: each request under it answered
// with that file of the pinned SDK, fetched from its directory on Hugging
// Face, as JavaScript.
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
// "fluffy", store "pin", record "seed": the directory's URL and its
// seed.json, the manifest), read on each request: a pin is made once, by
// the page, before it imports anything from sdk/.  This file is the
// site's (it changes with the page); what it serves never does.
//
// And every pinned file is kept here, in the cache CACHE, once fetched
// (the user, 2026-12-16: "should have always been cached because they're
// immutable"), by its content as the manifest gives it, not by its URL:
// the seed, the template and the kernel by their sha256s, the SDK's
// files by the SDK's tree and their paths in it.  So a copy is never
// stale, and a newer directory's kernel or SDK of the same bytes (a
// factory reset pins the newest) is found here, with no request.  The
// browser's HTTP cache can't keep them: Hugging Face answers each by a
// redirect to a CDN URL signed anew each time, a new cache entry each
// time.  Every answer Hugging Face gives for a pinned file is held to the
// manifest: its ETag (Hugging Face's: a file's Xet hash, or a small text
// file's git blob id; the publisher read each back from the Hub) must be
// the one the manifest gives (the user, 2026-12-18: "use huggingface etag
// for cache check"), else it is refused, not kept, and the page told (a
// file changed under its name); a 404 tells the page its directory is
// gone (deleted a year after its publish: the page offers a factory
// reset).
//
// The seed is read lazily by the SDK (HttpBase: Range requests); it is
// kept as CHUNK-sized pieces, each fetched once, and each request
// answered from them as the server would (206, Content-Range, the
// manifest's ETag).  The kernel, the data disk's template and the SDK's
// files are kept whole.  The page loads the pieces the guest hasn't read
// yet, one at a time, while the guest reads nothing (load, below; the
// user, 2026-12-18: "proactive disk load in client"), so that a seed,
// once whole here, boots with no network.  The page deletes what its pin
// doesn't name (a pin made anew, after a Factory reset).
const PIN = "fluffy";
const SDK = new URL("sdk/", self.registration.scope).href;
const CACHE = "fluffy-pinned";
// CACHE is in a storage bucket of its own where the browser has them
// (Chrome), not beside the user's data disk: a browser that needs room
// clears a bucket as a whole, and everything here can be fetched again,
// which the disk can't (the user, 2026-12-29: "our implementation can't
// risk dropping user data").  index.html opens it the same way.
const BUCKET = "fluffy-pinned";
// (Held while it opens the cache: in a service worker Chrome's garbage
// collector takes a bucket that nothing holds, and then that never ends,
// and the page waited for ever for its SDK at one visit in five.
// test/sw.mjs.)
const opening = new Set();
async function kept() {
	const bucket = await navigator.storageBuckets?.open(BUCKET) ?? self;
	opening.add(bucket);
	try {
		return await bucket.caches.open(CACHE);
	} finally {
		opening.delete(bucket);
	}
}
// Nothing is kept with less room than this left to the site: the rest is
// the disk's.
const ROOM = 1024 * 1024 * 1024;
let asked = 0, answer;
function roomy() {
	if (Date.now() - asked > 10000) {
		asked = Date.now();
		answer = roomFor(ROOM);
	}
	return answer;
}
// Whether the site may store that much more.  Tried, as a file of holes
// that is given up again: navigator.storage.estimate() doesn't tell
// (Chrome's quota is always 10 GiB more than is used).  Only where there
// are buckets: Firefox writes such a file out.  index.html has the same.
async function roomFor(bytes) {
	if (!navigator.storageBuckets) return true;
	const name = `room-${crypto.randomUUID()}`;
	let root, file;
	try {
		root = await navigator.storage.getDirectory();
		file = await (await root.getFileHandle(name, { create: true })).createWritable();
	} catch {
		return true; // (no such files here, so no data disk in one)
	}
	try {
		await file.truncate(bytes);
		return true;
	} catch {
		return false;
	} finally {
		await file.abort().catch(() => {});
		await root.removeEntry(name).catch(() => {});
	}
}
async function keep(cache, key, response) {
	if (await roomy()) await cache.put(key, response).catch(() => {}); // (no room after all)
}
// A pinned file is kept under KEPT (a URL of this site's, never fetched)
// by its content: KEPT<sha256> (a seed's piece N: KEPT<sha256>?piece=N),
// an SDK's file KEPT sdk-<tree>/<path>.
const KEPT = new URL("pinned/", self.registration.scope).href;
// The page's proactive load: LOAD?piece=N (load, below).
const LOAD = new URL("load", self.registration.scope).href;
// The seed's pieces: 1 MiB, a multiple of the SDK's 256 KiB chunks, so
// that a range it asks for is a few pieces, each a cache entry.
const CHUNK = 1024 * 1024;
// How long the guest must have read nothing before the load fetches a
// piece: its reads come in bursts (a boot, a command), and the next read
// of a burst finds the network free.
const IDLE = 1000;

// A new service worker takes over at once, and the pages there are now:
// it does as the old one did.  The page asks for a claim when it finds
// itself without one (its first load, before this was there; or a load
// that bypassed it, Shift+Reload).
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (e) => e.waitUntil(self.clients.claim()));
self.addEventListener("message", (e) => {
	if (e.data === "claim") e.waitUntil(self.clients.claim());
});

// Compiled programs that the machine keeps from visit to visit (the SDK's
// js/web/prog-store.ts, which says why they pass through here): a POST is
// answered with its own bytes, a GET with what the cache "programs" has.
const PROGRAMS = new URL("programs/", self.registration.scope).href;
async function program(request) {
	if (request.method === "POST") return new Response(await request.arrayBuffer(), { headers: { "content-type": "application/wasm" } });
	return await (await caches.open("programs")).match(request) ?? new Response(null, { status: 404 });
}

self.addEventListener("fetch", (e) => {
	if (e.request.url.startsWith(PROGRAMS)) return e.respondWith(program(e.request));
	if (e.request.method !== "GET") return;
	const url = e.request.url;
	if (url.startsWith(SDK)) e.respondWith(sdk(new URL(url).pathname.slice(new URL(SDK).pathname.length)));
	else if (url.startsWith(LOAD)) e.respondWith(load(Number(new URL(url).searchParams.get("piece"))));
	else if (e.request.mode === "navigate") e.respondWith(isolated(e.request));
	// A file of a Hugging Face dataset (or of a copy laid out alike: the
	// page's ?seed=): the pinned directory's, kept here; any other (the
	// newest seed.json, which a first visit reads) the network's.
	else if (/\/resolve\/[^/]+\/./.test(new URL(url).pathname)) e.respondWith(resolved(e.request));
});

// The headers that isolate a page from other origins, without which a
// browser gives it no memory that threads share: the machine's, on
// several processors (index.html).  For the page, and for the scripts of
// its workers, which must say so too.
const ISOLATED = { "cross-origin-opener-policy": "same-origin", "cross-origin-embedder-policy": "require-corp" };
async function isolated(request) {
	const r = await fetch(request);
	if (!r.ok) return r;
	const headers = new Headers(r.headers);
	for (const [k, v] of Object.entries(ISOLATED)) headers.set(k, v);
	return new Response(r.body, { status: r.status, headers });
}

// The pin, or undefined.
const pinned = () => new Promise((ok, fail) => {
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

// The pinned file at url (the file itself, whatever the query: the SDK asks
// for the seed's blocks as ?kwb=N): its key, its ETag, and the seed's
// size; null for a URL that isn't one (or a pin of before 2026-12-18,
// which has no directory: the page refuses it).
function entry(pin, url) {
	const u = new URL(url);
	const file = u.origin + u.pathname;
	if (!pin?.directory || !file.startsWith(pin.url)) return null;
	const rest = file.slice(pin.url.length), man = pin.manifest;
	if (rest === man.seed.file) return { key: KEPT + man.seed.sha256, etag: man.seed.etag, size: man.seed.size };
	if (rest === man.template.file) return { key: KEPT + man.template.sha256, etag: man.template.etag };
	// (The kernel's bytes told the pages as they come: the page's ring
	// counts them.  The kernel for several processors: since 2026-12-25.)
	for (const k of [man.kernel, man["kernel-smp"]])
		if (rest === k?.file) return { key: KEPT + k.sha256, etag: k.etag, told: true };
	const path = rest.startsWith(man.sdk.dir) ? rest.slice(man.sdk.dir.length) : null;
	if (path && Object.hasOwn(man.sdk.etags, path)) return { key: `${KEPT}sdk-${man.sdk.sha256}/${path}`, etag: man.sdk.etags[path] };
	return null;
}

// A message to the site's pages.
async function tell(m) {
	for (const c of await self.clients.matchAll({ type: "window" })) c.postMessage(m);
}

// Hugging Face's answer r for the pinned file at url, held to its manifest
// entry e: a 404 tells the pages the pinned directory is gone; an answer
// whose ETag isn't the manifest's is refused (502), and the pages told.
// Any other answer is r.  Weak or strong: a small text file (the SDK's
// modules) comes brotli-compressed to a browser, which always asks for
// it, and then with the same tag weak, W/"<sha1>"; plain, as curl gets
// it, strong.  The tag is the file's git blob either way.
async function held(r, url, e) {
	if (r.status === 404) {
		void tell({ t: "gone", url });
		return r;
	}
	const etag = r.headers.get("etag");
	if (r.ok && etag?.replace(/^W\//, "") !== `"${e.etag}"`) {
		void tell({ t: "refused", url, etag, want: e.etag });
		return new Response(`sw.js: ${url}: its ETag is ${etag}, not "${e.etag}" as its seed.json says: refused`, { status: 502 });
	}
	return r;
}

// A request for a dataset's file: the pinned seed's, from its pieces; the
// pin's other files, whole; anything else, the network's.
async function resolved(request) {
	const e = entry(await pinned(), request.url);
	if (!e) return fetch(request);
	const u = new URL(request.url);
	const file = u.origin + u.pathname;
	if (e.size === undefined) return whole(file, e);
	return guest(() => ranged(file, e, request.headers.get("range")));
}

// The pinned SDK's file at path (its path in the SDK's directory).
async function sdk(path) {
	const pin = await pinned();
	if (!pin?.directory) return new Response("sw.js: this browser has no pin yet, so no SDK", { status: 404 });
	const url = new URL(pin.manifest.sdk.dir + path, pin.url).href;
	const e = entry(pin, url);
	if (!e) return new Response(`sw.js: ${path}: not a file of the pinned SDK`, { status: 404 });
	const r = await whole(url, e);
	if (!r.ok) return new Response(`sw.js: ${url}: HTTP ${r.status}`, { status: r.status === 404 ? 404 : 502 });
	const types = { js: "text/javascript", mjs: "text/javascript", json: "application/json", wasm: "application/wasm" };
	const type = types[path.slice(path.lastIndexOf(".") + 1)] ?? r.headers.get("content-type") ?? "application/octet-stream";
	return new Response(r.body, { headers: { "content-type": type, ...ISOLATED } });
}

// The pinned file at url, whole: CACHE's copy, else fetched, held to its
// manifest entry e, and kept.  Only a 200 is kept: anything else is
// answered and asked again next time.  An entry that is told (the
// kernel's): how many of its bytes have come, told the pages as they
// come, at most every 256 KiB, and at the end.
async function whole(url, e) {
	const cache = await kept();
	const hit = await cache.match(e.key);
	if (hit) return hit;
	const r = await held(await fetch(url, { cache: "no-store" }), url, e);
	if (r.status !== 200) return r;
	const headers = { "content-type": r.headers.get("content-type") ?? "application/octet-stream" };
	const body = e.told ? await counted(r, e.key) : await r.arrayBuffer();
	await keep(cache, e.key, new Response(body, { headers }));
	return new Response(body, { headers });
}

async function counted(r, key) {
	const parts = [], reader = r.body.getReader();
	let got = 0, told = 0;
	for (;;) {
		const { done, value } = await reader.read();
		if (done) break;
		parts.push(value);
		got += value.length;
		if (got - told >= 256 * 1024) {
			told = got;
			void tell({ t: "bytes", key, got });
		}
	}
	void tell({ t: "bytes", key, got });
	const body = new Uint8Array(got);
	let at = 0;
	for (const p of parts) {
		body.set(p, at);
		at += p.length;
	}
	return body.buffer;
}

// The guest's reads of the seed: how many are being answered, and when the
// last one ended.  The load waits until none is, and none was for IDLE
// ms (the guest's reads always win), and gives up the piece it is
// fetching to one that wants the network (loading: its pieces, and its
// fetch's AbortController).
let reading = 0, lastRead = 0, loading = null;
async function guest(read) {
	reading++;
	try {
		return await read();
	} finally {
		reading--;
		lastRead = Date.now();
	}
}

// The bytes `range` names (one "bytes=A-B" or "bytes=A-") of the seed at
// url (its manifest entry e), answered as Hugging Face answers it, from
// CACHE's pieces; the pieces it lacks fetched (each run of them in one
// Range request) and kept.  Anything else (another form of range, pieces
// that failed) goes to the network as it is, held to the manifest, and
// nothing of it is kept.
const flight = new Map(); // "key#piece" -> its bytes, while fetched
async function ranged(url, e, range) {
	const direct = async () => held(await fetch(url, { headers: range ? { range } : {}, cache: "no-store" }), url, e);
	const m = /^bytes=(\d+)-(\d*)$/.exec(range ?? "");
	if (!m) return direct();
	const start = Number(m[1]);
	if (start >= e.size) return new Response(null, { status: 416, headers: { "content-range": `bytes */${e.size}` } });
	const end = Math.min(m[2] === "" ? Infinity : Number(m[2]) + 1, e.size); // exclusive
	const cache = await kept();
	const p0 = Math.floor(start / CHUNK), p1 = Math.ceil(end / CHUNK);
	// Each piece: CACHE's, one being fetched (the load's, maybe), or part of
	// a run fetched here.
	const pieces = [], runs = [];
	let run = null, waits = false;
	for (let p = p0; p < p1; p++) {
		let got = flight.get(`${e.key}#${p}`);
		if (got) waits = waits || !!loading?.pieces.has(p);
		else {
			const hit = await cache.match(`${e.key}?piece=${p}`);
			if (hit) got = hit.arrayBuffer().then((b) => new Uint8Array(b));
		}
		if (got) {
			run = null;
			pieces.push(got);
			continue;
		}
		if (!run) runs.push(run = { from: p, to: p });
		run.to = p + 1;
		pieces.push(null);
	}
	// The network wanted: the load's piece gives way, unless this read
	// waits for it.
	if (runs.length && !waits) loading?.abort.abort();
	for (const r of runs) fetchRun(cache, url, e, r.from, r.to).forEach((got, i) => { pieces[r.from + i - p0] = got; });
	let bytes;
	try {
		bytes = await Promise.all(pieces);
	} catch (err) {
		return err.response ?? direct();
	}
	const body = new Uint8Array(end - start);
	for (let i = 0, p = p0; i < bytes.length; i++, p++) {
		const at = p * CHUNK;
		const a = Math.max(start, at), b = Math.min(end, at + bytes[i].length);
		if (b > a) body.set(bytes[i].subarray(a - at, b - at), a - start);
	}
	return new Response(body, { status: 206, headers: {
		"content-type": "application/octet-stream",
		"content-range": `bytes ${start}-${end - 1}/${e.size}`,
		"accept-ranges": "bytes",
		etag: `"${e.etag}"`,
	} });
}

// The pieces [from, to) of the seed at url (its manifest entry e), in one
// Range request, each kept, and the pages told: a promise of each one's
// bytes, in `flight` while fetched.  An answer that isn't that range, or
// isn't held to the manifest, fails them (err.response: the answer to
// give, when it was Hugging Face's refusal or the manifest's).
function fetchRun(cache, url, e, from, to, signal) {
	const done = [], got = [];
	for (let p = from; p < to; p++) {
		const piece = new Promise((ok, fail) => done.push({ ok, fail }));
		piece.catch(() => {});
		flight.set(`${e.key}#${p}`, piece);
		got.push(piece);
	}
	const settle = (f) => { for (let p = from; p < to; p++) flight.delete(`${e.key}#${p}`); done.forEach(f); };
	(async () => {
		const res = await held(await fetch(url, { headers: { range: `bytes=${from * CHUNK}-${to * CHUNK - 1}` }, cache: "no-store", signal }), url, e);
		const cr = /^bytes (\d+)-(\d+)\/(\d+)$/.exec(res.headers.get("content-range") ?? "");
		if (res.status !== 206 || !cr || Number(cr[1]) !== from * CHUNK || Number(cr[3]) !== e.size)
			throw Object.assign(new Error(`HTTP ${res.status}`), res.ok ? {} : { response: res });
		const all = new Uint8Array(await res.arrayBuffer());
		if (all.length !== Math.min(to * CHUNK, e.size) - from * CHUNK) throw new Error("short answer");
		const out = [];
		for (let p = from; p < to; p++) {
			const piece = all.slice((p - from) * CHUNK, Math.min((p - from + 1) * CHUNK, all.length));
			out.push(piece);
			await keep(cache, `${e.key}?piece=${p}`, new Response(piece));
			void tell({ t: "piece", key: e.key, piece: p });
		}
		settle((d, i) => d.ok(out[i]));
	})().catch((err) => settle((d) => d.fail(err)));
	return got;
}

// The page's proactive load of the pinned seed's piece p: 204 once it is
// here (fetched, or here already); 503 when it gave way to the guest, or
// the guest kept reading for a minute (the page asks again); 504 when the
// network failed (the page asks again later); else Hugging Face's answer
// (404: gone; 502: refused); 507: no room to keep it.  Fetched only once the guest has read
// nothing for IDLE ms, and given up (aborted) as soon as the guest wants
// the network for another piece.
async function load(p) {
	const pin = await pinned();
	const e = pin?.directory ? entry(pin, pin.url + pin.manifest.seed.file) : null;
	if (!e || !(p >= 0 && p * CHUNK < e.size)) return new Response("sw.js: no such piece of a pinned seed", { status: 404 });
	const cache = await kept();
	const busy = () => new Response(null, { status: 503 });
	for (const t = Date.now(); reading > 0 || Date.now() - lastRead < IDLE;) {
		if (Date.now() - t > 60000) return busy();
		await new Promise((later) => setTimeout(later, 100));
	}
	if (await cache.match(`${e.key}?piece=${p}`)) return new Response(null, { status: 204 });
	if (!await roomy()) return new Response(null, { status: 507 });
	const ongoing = flight.get(`${e.key}#${p}`);
	if (ongoing) return ongoing.then(() => new Response(null, { status: 204 }), () => busy());
	const abort = new AbortController();
	loading = { pieces: new Set([p]), abort };
	try {
		await fetchRun(cache, pin.url + pin.manifest.seed.file, e, p, p + 1, abort.signal)[0];
		return new Response(null, { status: 204 });
	} catch (err) {
		return err.response ?? (err.name === "AbortError" ? busy() : new Response(null, { status: 504 }));
	} finally {
		if (loading?.abort === abort) loading = null;
	}
}
