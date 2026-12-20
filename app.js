import { load } from "./vt.js";
// The page's lane: its <html data-lane>, none for the site's own page
// (index.html), "light" for light/index.html (the user, 2026-12-20: "publish
// light manifest that try.libfluffy.so/light can grab from a swctl
// upgrade"): the light world, published as soon as the light lane of a
// build of main passes, before the rest of the build (NOTES, "Light").
// One page, two apps: each lane its own seed's site, and its own names
// for everything it keeps in the browser (NAME, below), so that the two
// never touch each other's pin, disk, session or copies; light/ has its
// own service worker and manifest, so it installs as an app of its own.
const LANE = document.documentElement.dataset.lane ?? "";
// The seed's site, where seed.json is: Hugging Face's dataset at main, as
// published at the end of every green build of main
// (.buildkite/images.yml; the light lane's under unkernel-light/), or
// ?seed=URL (a copy laid out alike: tests).
const SEED = `https://huggingface.co/datasets/fluffy-linux/images/resolve/main/${LANE ? `unkernel-${LANE}` : "unkernel"}/`;
// The lane's name, which every name below starts with ("fluffy",
// "fluffylight": no hyphen between, so that no name of one lane starts
// with the other's "fluffy-").
const NAME = `fluffy${LANE}`;
// The seed the first disk (/dev/wda, read-only), its sprout the second
// (/dev/wdb), mounted by the kernel as one root, and Fluffy's own PID 1
// (NOTES, "Unkernel boots Fluffy as a machine does").
// A tab's machine loses its power at every reload, and a phone may
// close a tab it hid: whatever was written only to the guest's memory is
// lost then (the data disk keeps each flush, and nothing else).  Linux
// keeps written data in memory for up to 30 s, and btrfs commits every
// 30 s; here both take a second: dirty pages older than 1 s written back
// each second (the sysctls vm.dirty_expire_centisecs and
// vm.dirty_writeback_centisecs, set from the line by the kernel's
// sysctl.* parameters) and a btrfs commit each second (commit=1), so
// that a reload loses about the last two seconds' writes, as a power cut
// would, and btrfs mounts its last commit.
// loglevel=4: on the console, which is the shell's, only the kernel's
// errors and worse (its info, and journald's and udevd's lines through
// it, are in dmesg).
const CMDLINE = "console=hvc0 loglevel=4 root=/dev/wdb rootfstype=btrfs rootflags=device=/dev/wda,device=/dev/wdb,commit=1 rw init=/swmount" +
	" sysctl.vm.dirty_expire_centisecs=100 sysctl.vm.dirty_writeback_centisecs=100";
// The data disk's name: OPFS kwdisk/<NAME>-<version>/ (before, the
// IndexedDB database kwdisk:<NAME>-<version>).
const STORE = NAME;
// The pin: the database PIN, its store "pin", the record "seed".
const PIN = NAME;
// The guest's network: the SDK's user-mode stack (its NetStack, built in
// the kernel worker from the spec below) over one WebSocket to Fluffy's
// Wisp relay, WISP (or ?wisp=URL, a copy: tests), which carries the
// guest's TCP connections to the hosts its own policy allows (swctl's
// registry, ghcr.io, and its images' CDN), and refuses the rest.  The
// relay decides, not this page: anyone can speak Wisp to it directly.
// The guest sets its own address, the one the SDK gives it
// (unkernel-system's kwnet: 10.0.2.15, the gateway 10.0.2.2, DNS
// 10.0.2.3); its names are answered with stand-in addresses the relay
// maps back (Wisp has no DNS).  Always on, no setting: a relay that is
// down is a guest whose connections fail, as a machine's would with its
// cable out.
const WISP = "wss://relay.libfluffy.so/";
const wisp = new URL(new URLSearchParams(location.search).get("wisp") ?? WISP, location.href).href;

const status = document.getElementById("status");
const light = document.getElementById("light");
const reset = document.getElementById("reset");
const out = document.getElementById("out");
const kbd = document.getElementById("kbd");
const term = document.getElementById("term");
const cell = document.getElementById("cell");
// say: the status, in the power button's menu, and its light: yellow
// (on the way: loading, booting... unless said), green (running), red
// (stopped, failed).
const say = (m, colour = "yellow") => { status.textContent = m; light.dataset.light = colour; };

// The power button (the user, 2026-12-17: "I can't reload a page from an
// installed web app.  How about instead we replace the top status bar
// with a floating power button top right.  It has red halt, yellow
// loading, green booting circle on the left.  You can tap it for a drop
// down offering stop, start, restart, factory reset?"): a tap opens its
// menu, a tap elsewhere closes it.  What each does is the machine's, set
// once it runs (power, below); Start works from any stop, a failed load
// too.
const power = document.getElementById("power");
const menu = document.getElementById("menu");
const item = (id) => document.getElementById(id);
const showMenu = (open) => { menu.hidden = !open; power.setAttribute("aria-expanded", String(open)); };
power.addEventListener("click", (e) => { e.stopPropagation(); showMenu(menu.hidden); });
addEventListener("click", (e) => { if (!menu.hidden && !menu.contains(e.target)) showMenu(false); });
// Start: a load of the page again (an installed app has no reload button),
// which boots, or resumes a saved session.
item("start").addEventListener("click", () => location.reload());
const powered = (running) => {
	item("stop").disabled = !running;
	item("restart").disabled = !running;
	item("start").disabled = running;
};

// --- The console ----------------------------------------------------------
// libghostty-vt's terminal (vt.js), cols by rows; its frames drawn once
// per animation frame: the rows that left its screen appended to the
// history (#hist, at most MAX_LINES rows, the oldest dropped), the
// screen's changed rows (#screen) redrawn.  On the alternate screen
// (vim, less, top) the history is hidden, as a terminal's is.  Replies
// to the guest's queries (where the cursor is, ...) go to the guest.
const hist = document.getElementById("hist");
const screenEl = document.getElementById("screen");
const MAX_LINES = 5000;
let cols = 80, rows = 24, vt = null, queued = false, histRows = 0, reply = () => {};
// ghostty-vt.wasm is beside this file (both lanes' pages load the one copy).
const vtLoaded = load(new URL("ghostty-vt.wasm", import.meta.url).href).then((m) => { vt = m.newTerminal(cols, rows, (b) => reply(b)); });
const row = (h) => `<div class="r">${h}</div>`;
// The history in blocks, one per frame that had any: its rows as lines
// of preformatted text (one element per frame, not per row, so that a
// flood of output costs the DOM little), its row count kept (data-n);
// the oldest blocks dropped while the rest hold MAX_LINES rows.
function draw(all = false) {
	queued = false;
	if (!vt) return;
	const f = vt.frame(all);
	flood = f.history.length >= 500;
	const h = f.history.slice(-MAX_LINES);
	if (h.length) {
		const b = document.createElement("div");
		b.dataset.n = h.length;
		b.innerHTML = h.join("\n") + (h.at(-1) === "" ? "\n" : "");
		hist.append(b);
		histRows += h.length;
		while (histRows - Number(hist.firstChild.dataset.n) >= MAX_LINES) {
			histRows -= Number(hist.firstChild.dataset.n);
			hist.firstChild.remove();
		}
	}
	while (screenEl.children.length < f.screen.length) screenEl.insertAdjacentHTML("beforeend", row(""));
	while (screenEl.children.length > f.screen.length) screenEl.lastChild.remove();
	f.screen.forEach((h, y) => { if (h !== null) screenEl.children[y].innerHTML = h; });
	const alt = vt.alternate;
	if (hist.hidden !== alt) hist.hidden = alt;
	if (atBottom) out.scrollTop = out.scrollHeight;
}
// The guest's bytes, drawn at the next frame; in a flood of output (the
// last frame's history 500 rows or more), at most five frames a second:
// the rows in between are never drawn (only the last MAX_LINES are kept).
let flood = false;
function put(bytes) {
	vt.write(bytes);
	if (queued) return;
	queued = true;
	if (flood) setTimeout(() => requestAnimationFrame(() => draw()), 200);
	else requestAnimationFrame(() => draw());
}

// The console's size in characters: the <pre>'s inner box over one
// character's width (a run of them measured, in the console's font) and
// its line height.  The guest is told on start and on every change (the
// window, a phone's keyboard opening and closing), as a terminal's
// window size (the SDK's resize(): the tty's rows and columns, and
// SIGWINCH to its foreground program).  (Upstream's web demo,
// web/src/terminals.ts, MIT, Pooya Parsa.)
cell.textContent = "M".repeat(100);
let resize = () => {};
function measure() {
	const st = getComputedStyle(out);
	const w = out.clientWidth - parseFloat(st.paddingLeft) - parseFloat(st.paddingRight);
	const h = out.clientHeight - parseFloat(st.paddingTop) - parseFloat(st.paddingBottom);
	const c = Math.max(20, Math.floor(w / (cell.getBoundingClientRect().width / 100)));
	const r = Math.max(5, Math.floor(h / parseFloat(st.lineHeight)));
	if (c === cols && r === rows) return;
	cols = c;
	rows = r;
	// What's on the screen drawn first (rows that leave it now are history),
	// then the terminal resized (its screen reflowed) and drawn whole.
	if (vt) {
		draw();
		vt.resize(cols, rows, cell.getBoundingClientRect().width / 100, parseFloat(st.lineHeight));
		draw(true);
	}
	resize(cols, rows);
}

// The console follows its newest line while the user is there: whether
// the view is at the bottom is known from its scroll events, the user's
// (and the console's own, which only go down), not measured when text
// arrives: the console gets shorter without one (a phone's keyboard
// opening), and measured then, the newest line is behind the keyboard
// and the console stopped following for good.  Shorter while at the
// bottom, it is put back there (a ResizeObserver; the visual viewport,
// which iOS's keyboard shrinks alone).  Scrolled up, it stays; at the
// bottom again, it follows; a key, or the keyboard opening, takes it
// back to the bottom.  (Upstream's web demo, web/src/bottom.ts, MIT,
// Pooya Parsa.)
let atBottom = true;
const toBottom = () => { atBottom = true; out.scrollTop = out.scrollHeight; };
out.addEventListener("scroll", () => { atBottom = out.scrollHeight - out.scrollTop - out.clientHeight < 5; }, { passive: true });
const keep = () => { if (atBottom) out.scrollTop = out.scrollHeight; };
new ResizeObserver(() => { measure(); keep(); }).observe(out);
globalThis.visualViewport?.addEventListener("resize", keep);

// Two fingers pinching the console make its font bigger or smaller, 5 to
// 32 px (the user, 2026-12-16: "Pinch to zoom on mobile + recalc console
// width would be nice"; down to 5 px since 2026-12-18: "top doesn't fit even
// at min zoom", 80 columns on a phone): the console's own font, not the page's zoom,
// which would leave its rows and columns as they were; each change
// measured again and told to the guest, as a resize is.  Kept in this
// browser for the next load (localStorage: a convenience, so a browser
// that refuses it only forgets it).
const FONT = "fluffy-console-font";
const font = (px) => {
	document.documentElement.style.setProperty("--font", `${px}px`);
	measure();
	keep();
};
let fontPx = 14;
try {
	fontPx = Math.min(32, Math.max(5, Number(localStorage.getItem(FONT)) || 14));
} catch {}
font(fontPx);
let pinch = null;
const spread = (t) => Math.hypot(t[0].clientX - t[1].clientX, t[0].clientY - t[1].clientY);
out.addEventListener("touchstart", (e) => { if (e.touches.length === 2) pinch = { from: spread(e.touches), px: fontPx }; }, { passive: true });
out.addEventListener("touchmove", (e) => {
	if (!pinch || e.touches.length !== 2) return;
	e.preventDefault();
	const px = Math.round(Math.min(32, Math.max(5, pinch.px * spread(e.touches) / pinch.from)) * 2) / 2;
	if (px !== fontPx) font(fontPx = px);
}, { passive: false });
out.addEventListener("touchend", (e) => {
	if (!pinch || e.touches.length === 2) return;
	pinch = null;
	try {
		localStorage.setItem(FONT, String(fontPx));
	} catch {}
});
kbd.addEventListener("focus", toBottom);
// A tap (a click) on the console opens the keyboard: the textarea
// focused, unless the click ended a selection of the console's text.  A
// touch keeps the focus where it is (a finger's mousedown would take it
// from the textarea, and the keyboard would close and open again); a
// mouse's moves it, so that its drag selects text.
let touch = false;
term.addEventListener("pointerdown", (e) => { touch = e.pointerType !== "mouse"; });
term.addEventListener("mousedown", (e) => { if (touch && document.activeElement === kbd) e.preventDefault(); });
term.addEventListener("click", () => { if (getSelection().isCollapsed) kbd.focus(); });

// Keys that aren't text (Enter, arrows, Esc, F1...), and any key with Ctrl
// or Alt: what the guest's terminal sends for them, libghostty's key
// encoder's (it follows the guest's modes: cursor keys in application mode
// are ESC O A, not ESC [ A, as vim and less ask).  Text is beforeinput's.
// Input for the guest; the user's, which takes the console to its
// bottom and makes the machine one worth keeping (touched).
let write = () => {}, touched = false;
const send = (s) => { touched = true; toBottom(); write(s); };
kbd.addEventListener("keydown", (e) => {
	if (!vt || e.isComposing || e.metaKey || /^(Unidentified|Process|Dead|Shift|Control|Alt|Meta|CapsLock|NumLock|AltGraph)$/.test(e.key)) return;
	if (e.key.length === 1 && !e.ctrlKey && !e.altKey) return;
	if (key(e.code, e.key.length === 1 ? e.key : "", { ctrl: e.ctrlKey, alt: e.altKey, shift: e.shiftKey })) e.preventDefault();
});

// The key row: on a phone, while its keyboard is open, a row above it
// with the keys a phone's keyboard lacks (the user, 2026-12-16: "Only on
// mobile, and only when the keyboard is showing, show a row above it that
// adds Ctrl, Alt, Esc, arrow keys, anything else you can think of"):
// keys only, no characters a phone's keyboard has (the user: "My phone
// has | ~ \\/ we can probably drop those").  Ctrl
// and Alt are held for the next key, from the row or the keyboard (shown
// pressed), and let go after it; a second tap lets go without one.  A
// row key keeps the keyboard open: its touch doesn't take the focus
// (pointerdown's default, which brings the mousedown that would).
const ROW = [["Esc", "Escape"], ["Tab", "Tab"], ["Ctrl"], ["Alt"], ["←", "ArrowLeft"], ["↓", "ArrowDown"], ["↑", "ArrowUp"],
	["→", "ArrowRight"], ["Home", "Home"], ["End", "End"],
	["PgUp", "PageUp"], ["PgDn", "PageDown"]];
const keys = document.getElementById("keys");
const held = { Ctrl: false, Alt: false };
const buttons = {};
for (const [label, seq] of ROW) {
	const b = buttons[label] = document.createElement("button");
	b.type = "button";
	b.tabIndex = -1;
	b.textContent = label;
	if (!seq) b.setAttribute("aria-pressed", "false");
	b.addEventListener("pointerdown", (e) => e.preventDefault());
	b.addEventListener("click", () => {
		if (seq) return key(seq, "");
		held[label] = !held[label];
		b.setAttribute("aria-pressed", String(held[label]));
	});
	keys.append(b);
}
// The held keys let go (after the key they were held for).
function release() {
	for (const k of ["Ctrl", "Alt"]) {
		held[k] = false;
		buttons[k].setAttribute("aria-pressed", "false");
	}
}
// A key (KeyboardEvent.code's name, and the text it types) with the held
// keys and mods, as the encoder makes it, sent; false if it sends nothing.
function key(code, text, mods = {}) {
	const s = vt?.encodeKey(code, text, { ...mods, ctrl: mods.ctrl || held.Ctrl, alt: mods.alt || held.Alt });
	release();
	if (!s) return false;
	send(s);
	return true;
}
// Text, with the held keys on its first character (a word from the
// keyboard's suggestions takes Ctrl on its first): a letter or digit is
// that key, through the encoder; anything else as a terminal's Ctrl
// makes it (@[\\]^_ and ? their control characters) and Alt its meta (Esc
// before it).
function typed(s) {
	if (held.Ctrl || held.Alt) {
		const c = s[0];
		const code = /[a-z]/i.test(c) ? `Key${c.toUpperCase()}` : /[0-9]/.test(c) ? `Digit${c}` : null;
		const k = code && vt?.encodeKey(code, c, { ctrl: held.Ctrl, alt: held.Alt, shift: c !== c.toLowerCase() });
		if (k) s = k + s.slice(1);
		else {
			if (held.Ctrl && /^[@-_?]/.test(s)) s = (s[0] === "?" ? "\x7f" : String.fromCharCode(s.charCodeAt(0) & 0x1f)) + s.slice(1);
			if (held.Alt) s = "\x1b" + s;
		}
		release();
	}
	send(s);
}
// Shown on a touch screen while the console has the focus and the window
// is shorter than its tallest in this orientation (the screen's, which a
// keyboard doesn't change) by more than a keyboard's worth of rows (a phone's keyboard opening shrinks the visual viewport:
// Chrome's page with it, iOS's view alone); a phone without a keyboard
// open (closed by its back key, the focus kept) shows none.
const phone = matchMedia("(hover: none) and (pointer: coarse)").matches;
const tallest = new Map();
function keyRow() {
	const vv = globalThis.visualViewport;
	const h = vv ? vv.height : innerHeight;
	const turn = screen.orientation?.type ?? String(screen.width > screen.height);
	const t = Math.max(tallest.get(turn) ?? 0, h);
	tallest.set(turn, t);
	const show = phone && document.activeElement === kbd && t - h > 150;
	keys.hidden = !show;
	// (iOS shrinks only the visual viewport: the page made that tall, so
	// that the row sits on the keyboard, not behind it.  On every resize,
	// not only when the row comes and goes: a keyboard changes its height
	// while open (Gboard's strip of suggestions or tools), and a page left
	// at the old height leaves a gap between the row and the keyboard, or
	// the row behind it.)
	const px = show && vv ? `${vv.height}px` : "";
	if (document.body.style.height === px) return;
	document.documentElement.style.height = px;
	document.body.style.height = px;
	keep();
}
if (phone) {
	keyRow();
	globalThis.visualViewport?.addEventListener("resize", keyRow);
	addEventListener("resize", keyRow);
	kbd.addEventListener("focus", keyRow);
	kbd.addEventListener("blur", keyRow);
}
// Text, from a keyboard or a phone's, and what a phone sends for Enter
// and Backspace when its keydown says nothing ("Unidentified").
kbd.addEventListener("beforeinput", (e) => {
	e.preventDefault();
	if (e.inputType === "insertLineBreak" || e.inputType === "insertParagraph") send("\r");
	else if (e.inputType === "deleteContentBackward") send("\x7f");
	else if (e.data) typed(e.data);
});
kbd.addEventListener("paste", (e) => {
	e.preventDefault();
	send(e.clipboardData.getData("text").replace(/\r?\n/g, "\r"));
});

// --- The pin --------------------------------------------------------------
// An IndexedDB request's result, or its error.
const done = (q) => new Promise((ok, fail) => { q.onsuccess = () => ok(q.result); q.onerror = () => fail(q.error); });

// The pin's store, through fn(store).
async function pins(mode, fn) {
	const q = indexedDB.open(PIN, 1);
	q.onupgradeneeded = () => q.result.createObjectStore("pin");
	const db = await done(q);
	try {
		return await fn(db.transaction("pin", mode).objectStore("pin"));
	} finally {
		db.close();
	}
}

// What this browser boots: the pin, made on the first visit from
// seed.json (the newest directory's: its name, its URL at main, and its
// seed.json), kept for good.  A pin of before 2026-12-18 (by a dataset
// revision: it has no directory) is returned as it is: boot() refuses it.
async function pinned() {
	const kept = await pins("readonly", (s) => done(s.get("seed")));
	if (kept) return kept;
	const base = new URL(new URLSearchParams(location.search).get("seed") ?? SEED, location.href);
	say("Reading seed.json...");
	const r = await fetch(new URL("seed.json", base), { cache: "no-cache" });
	if (!r.ok) throw new Error(`seed.json: HTTP ${r.status}`);
	const man = await r.json();
	if (!/^[0-9T-]+Z-[0-9a-f]{7}$/.test(man.directory ?? "")) throw new Error("seed.json names no directory to pin");
	const pin = { directory: man.directory, url: new URL(`${man.directory}/`, base).href, manifest: man, complete: false };
	// Kept unless another tab pinned one first (add refuses a record
	// that's there): then that one, so that every tab boots one seed.
	await pins("readwrite", (s) => done(s.add(pin, "seed"))).catch((e) => {
		if (e?.name !== "ConstraintError") throw e;
	});
	return await pins("readonly", (s) => done(s.get("seed")));
}
// The pinned directory's file of the manifest's entry `key` (seed,
// template, kernel): its URL and its sha256.
const file = (pin, key) => ({ url: new URL(pin.manifest[key].file, pin.url).href, sha256: pin.manifest[key].sha256 });

// --- The SDK --------------------------------------------------------------
// The site's service worker (sw.js) in charge of this page, so that the
// site's sdk/ is the pinned SDK.  On a first visit it isn't yet, nor on a
// load that bypassed it (Shift+Reload): asked to claim the page, then.
async function controlled() {
	const sw = navigator.serviceWorker;
	if (!sw) throw new Error("this browser has no service workers here (they need https; some private modes turn them off)");
	await sw.register("sw.js");
	const reg = await sw.ready;
	// This page's own (light/'s for light/index.html): the site's sw.js
	// controls a light/ page that loaded before light/sw.js was there.
	if (sw.controller?.scriptURL === reg.active.scriptURL) return;
	const claimed = new Promise((ok) => sw.addEventListener("controllerchange", ok, { once: true }));
	reg.active.postMessage("claim");
	await claimed;
}

// A pinned file (the template, the kernel), whole, checked against its
// pinned sha256 where the browser can (crypto.subtle: https, or this
// machine).
async function fetchPinned(f, what) {
	say(`Fetching ${what}...`);
	const r = await fetch(f.url);
	if (!r.ok) throw new Error(`${f.url}: HTTP ${r.status}`);
	const bytes = new Uint8Array(await r.arrayBuffer());
	if (crypto.subtle) {
		const sum = Array.from(new Uint8Array(await crypto.subtle.digest("SHA-256", bytes)), (b) => b.toString(16).padStart(2, "0")).join("");
		if (sum !== f.sha256) throw new Error(`${f.url} is not ${what} the pin names (sha256 ${sum})`);
	}
	return bytes;
}

// --- One tab at a time ----------------------------------------------------
// The data disk's Web Lock, held until the page goes away.  (Upstream's
// web demo, web/src/data.ts and boot.ts' claimDisk, MIT, Pooya Parsa.)
const LOCK = `${STORE}-data`;
// The lock, if free: its release, else null (no Web Locks: as if held).
const lockIfFree = () => new Promise((got) => navigator.locks
	? navigator.locks.request(LOCK, { ifAvailable: true }, (lock) => lock ? new Promise((release) => got(release)) : got(null))
	: got(() => {}));
// Resolves once the tab that held the lock let go of it, this tab shown
// and a second later, so that a tab that reloads takes it back first
// (the reload is the shown tab's); never if `signal` aborts.  It doesn't
// take the lock: lockIfFree() may still find it taken.
async function freed(signal) {
	try {
		await navigator.locks.request(LOCK, { signal }, () => {});
	} catch {
		return new Promise(() => {});
	}
	while (document.visibilityState !== "visible")
		await new Promise((shown) => document.addEventListener("visibilitychange", shown, { once: true }));
	await new Promise((later) => setTimeout(later, 1000));
	if (signal.aborted) return new Promise(() => {});
}
// The data disk this tab's: true ("handed" when another tab had it and
// let go of it while this one asked), or false when the user starts it
// without the disk while another tab has it (a required question:
// start without it, or close this tab, which a browser refuses for a tab
// the user opened: then it asks on).  The other tab closing meanwhile,
// this one takes the disk.
async function claim() {
	if (await lockIfFree()) return true;
	say("Open in another tab");
	const ask = document.getElementById("ask"), note = document.getElementById("ask-note");
	ask.hidden = false;
	const watch = new AbortController();
	const taken = (async () => {
		for (;;) {
			await freed(watch.signal);
			const release = await lockIfFree();
			if (watch.signal.aborted) {
				release?.();
				return new Promise(() => {});
			}
			if (release) return "handed";
		}
	})();
	try {
		for (;;) {
			const answer = new Promise((r) => {
				document.getElementById("ask-without").onclick = () => r(false);
				document.getElementById("ask-close").onclick = () => r("close");
			});
			const r = await Promise.race([answer, taken]);
			if (r !== "close") return r;
			window.close();
			await new Promise((later) => setTimeout(later, 500));
			note.textContent = "The browser keeps this tab open, as it does a tab the page didn't open: close it yourself, or start without the disk.";
			note.hidden = false;
		}
	} finally {
		watch.abort();
		ask.hidden = true;
	}
}

// --- The data disk --------------------------------------------------------
// A job on the data disk in a worker of its own (data-worker.js): OPFS's
// synchronous files are a dedicated worker's alone, and IndexedDB's
// batches stay off this thread.  Its progress to onProgress; resolves
// with its result, or rejects with its error (by name).  (Upstream's web
// demo, web/src/data.ts runDataJob(), MIT, Pooya Parsa.)
function dataJob(job, onProgress = () => {}) {
	const w = new Worker("data-worker.js", { type: "module", name: `${NAME}-data` });
	return new Promise((ok, fail) => {
		w.onmessage = ({ data: m }) => {
			if (m.t === "progress") onProgress(m.done, m.total);
			else if (m.t === "log") console.log(m.msg);
			else if (m.t === "done") ok(m.value);
			else fail(Object.assign(new Error(m.message), { name: m.name }));
		};
		w.onerror = (e) => fail(new Error(`the data disk's worker failed: ${e.message || "it did not start"}`));
		w.postMessage({ ...job, name: STORE });
	}).finally(() => w.terminate());
}
// The pinned seed's data disk in OPFS, where the page before kept it in
// IndexedDB: moved, once, under the lock, before the boot (the SDK's
// migrateDataDisk: the copy keeps the disk's uid and write generation,
// then the IndexedDB copy is fenced), then its IndexedDB blocks cleared
// in the background (clearMovedDataDisk; a reload cut off while they go,
// the next load goes on), the fenced meta kept, which an older page
// refuses instead of making a new disk there.  A move that fails leaves
// the IndexedDB disk as it was and stops the page, saying why: the next
// load tries again.  (Upstream's web demo, web/src/boot.ts
// migrationCheck(), MIT, Pooya Parsa, without its question: the user's
// disk is moved, never dropped.)
async function moved(version, dataDiskInfo) {
	const [idb, opfs] = await Promise.all(["idb", "opfs"].map((backend) => dataDiskInfo({ name: STORE, version, backend })));
	const clear = () => dataJob({ op: "clear-moved", version }).then(
		(n) => console.log(`data disk: the IndexedDB copy's ${n} blocks cleared`),
		(e) => console.warn(`data disk: clearing the IndexedDB copy failed, the next load goes on: ${e.message}`));
	if (idb.exists && idb.fenced) {
		if (idb.blocks && (idb.fencedFor === "migrated" || (opfs.complete && opfs.uid === idb.uid))) void clear();
		return;
	}
	if (!idb.exists || !idb.complete || opfs.complete) return;
	say("Moving the data disk to OPFS...");
	try {
		const r = await dataJob({ op: "migrate", version }, (n, of) => say(`Moving the data disk to OPFS: ${of ? Math.floor(100 * n / of) : 100}%...`));
		console.log(`data disk: ${r.blocks} blocks moved from IndexedDB to OPFS`);
	} catch (e) {
		throw new Error(`the data disk's move from IndexedDB to OPFS failed (${e.name}: ${e.message}); it is kept in IndexedDB as it was, and the next load tries again`);
	}
	void clear();
}

// --- The suspended session ----------------------------------------------
// The machine saved when a phone hid the tab: the IndexedDB database
// SESSION, its store "session", two records written in one transaction
// and deleted together: "meta", what it is (the pin it ran on, when, the
// console's screen), and "bytes", the SDK's encoded snapshot (the
// guest's memory without its free pages and file cache: some tens of
// MiB).  (Upstream's web demo, web/src/session.ts, MIT, Pooya Parsa.)
const SESSION = `${NAME}-session`;
// A transaction on the store, through fn(store), awaited until it
// committed (strict: on the device, where the browser has it).
async function session(mode, fn) {
	const q = indexedDB.open(SESSION, 1);
	q.onupgradeneeded = () => q.result.createObjectStore("session");
	const db = await done(q);
	try {
		const tx = db.transaction("session", mode, mode === "readwrite" ? { durability: "strict" } : undefined);
		const committed = new Promise((ok, fail) => {
			tx.oncomplete = ok;
			tx.onabort = () => fail(tx.error ?? new Error("the session's transaction was aborted"));
		});
		committed.catch(() => {});
		const r = await fn(tx.objectStore("session"));
		await committed;
		return r;
	} finally {
		db.close();
	}
}
const forget = () => session("readwrite", (s) => { s.clear(); });
// What a session must have run on to resume here: this pin's seed, data
// disk template, kernel and SDK.
const ranOn = (pin) => JSON.stringify(["seed", "template", "kernel", "sdk"].map((k) => pin.manifest[k].sha256));

// The files sw.js kept (its cache CACHE, by content: pinned/<sha256>,
// pinned/sdk-<tree>/...) that this pin doesn't name, deleted: a pin made
// anew (a Factory reset) leaves the old seed's.  A file this pin names
// stays, whichever pin fetched it.
const CACHE = `${NAME}-pinned`;
async function unpinnedDropped(pin) {
	const m = pin.manifest;
	const names = [m.seed.sha256, m.template.sha256, m.kernel.sha256, `sdk-${m.sdk.sha256}`];
	const cache = await caches.open(CACHE);
	for (const req of await cache.keys())
		if (!names.includes(/\/pinned\/([^/?]+)/.exec(new URL(req.url).pathname)?.[1])) await cache.delete(req);
}

// --- The disk's load -----------------------------------------------------
// The seed's pieces the guest hasn't read, fetched into sw.js's cache
// after the login prompt, one at a time (sw.js's load: each only while
// the guest reads nothing, and given up as soon as the guest wants the
// network), so that a seed whole in this browser boots with no network
// (the user, 2026-12-18: "proactive disk load in client").  Where it got
// to is sw.js's cache itself: a load cut short (a reload, a closed tab)
// goes on from there on the next visit.  When every piece is there, the
// pin is marked complete.  While it runs: the ring around the power
// button, filling clockwise, and the bar in its menu, with the size, the
// rate and the time left, smoothed (the user: "like any good download
// progress bar"); the rate counts every piece kept, the guest's reads'
// too.  Both go once the seed is whole: the UI as it was.
const CHUNK = 1024 * 1024; // sw.js's pieces
const ring = document.getElementById("ring");
const loadBox = document.getElementById("load");
const bar = document.getElementById("load-bar");
// The ring: a capsule around the power button (its shape, a pill, grown
// by the ring's margin), from the top's middle, clockwise; drawn anew
// when its size changes (the button's, or shown: hidden, it has none).
new ResizeObserver(() => {
	const { width: w, height: h } = ring.getBoundingClientRect();
	const s = 1.25, r = h / 2 - s;
	ring.setAttribute("viewBox", `0 0 ${w} ${h}`);
	const d = `M ${w / 2} ${s} H ${w - s - r} A ${r} ${r} 0 0 1 ${w - s - r} ${h - s} H ${s + r} A ${r} ${r} 0 0 1 ${s + r} ${s} Z`;
	for (const path of ring.children) path.setAttribute("d", d);
}).observe(ring);
// sw.js's word of each piece it keeps, and of the kernel's bytes as they
// come (the message listener, below).
const pieces = new Set();
const kernelBytes = new Set();
let loading = null; // the boot's diskLoad
const sleep = (ms) => new Promise((later) => setTimeout(later, ms));
// The load of the pinned seed: start() it (once); started.
function diskLoad(pin) {
	const m = pin.manifest.seed, km = pin.manifest.kernel;
	const key = new URL(`pinned/${m.sha256}`, location.href).href;
	const kkey = new URL(`pinned/${km.sha256}`, location.href).href;
	const n = Math.ceil(m.size / CHUNK);
	const total = km.size + m.size;
	const have = new Set();
	let got = 0, kgot = 0, rate = 0, before = null, tick = null;
	const add = (p) => {
		if (have.has(p)) return;
		have.add(p);
		got += Math.min(CHUNK, m.size - p * CHUNK);
	};
	pieces.add((k, p) => { if (k === key) add(p); });
	kernelBytes.add((k, b) => { if (k === kkey) kgot = Math.min(km.size, Math.max(kgot, b)); });
	const whole = () => kgot === km.size && have.size === n;
	// (Each part of the bar's line kept whole: a narrow menu breaks it at
	// the dots alone.)
	const mb = (b) => (b / 1e6).toFixed(1);
	const time = (s) => s < 60 ? `${Math.ceil(s)}\u00a0s` : `${Math.floor(s / 60)}\u00a0min\u00a0${Math.floor(s % 60)}\u00a0s`;
	// Each second: the rate (bytes kept a second, smoothed over the last
	// few), and what the ring and the bar show: the kernel's share first,
	// in its own blue (the user, 2026-12-20: "add the kernel to the ring
	// with a slightly different color"), then the disk's.
	const show = () => {
		const now = performance.now(), all = kgot + got;
		const r = before && (all - before.all) / ((now - before.at) / 1000);
		if (before) rate = rate ? rate * 0.8 + r * 0.2 : r;
		before = { at: now, all };
		const K = 100 * km.size / total, k = 100 * kgot / total, d = 100 * got / total, pct = k + d;
		ring.querySelector(".kfill").setAttribute("stroke-dasharray", `${k} 100`);
		ring.querySelector(".fill").setAttribute("stroke-dasharray", `0 ${K} ${d} 100`);
		bar.children[0].style.width = `${k}%`;
		bar.children[1].style.left = `${K}%`;
		bar.children[1].style.width = `${d}%`;
		bar.setAttribute("aria-valuenow", String(Math.floor(pct)));
		const left = rate >= 1000 ? `${time((total - all) / rate)}\u00a0left` : null;
		bar.setAttribute("aria-valuetext", `${mb(all)} of ${mb(total)} MB${left ? `, ${left}` : ""}`.replace(/\u00a0/g, " "));
		document.getElementById("load-what").textContent = kgot < km.size ? "Loading the kernel" : "Loading the disk";
		document.getElementById("load-pct").textContent = `${Math.floor(pct)}%`;
		document.getElementById("load-detail").textContent = [`${mb(all)}\u00a0/\u00a0${mb(total)}\u00a0MB`, rate >= 1000 && `${mb(rate)}\u00a0MB/s`, left].filter(Boolean).join(" · ");
	};
	const shown = (on) => {
		ring.classList.remove("done");
		ring.toggleAttribute("hidden", !on);
		loadBox.hidden = !on;
	};
	// Whole: the ring drawn full, then faded out (#ring.done), and only
	// then hidden; the menu's bar goes at once.
	const finished = () => {
		show();
		loadBox.hidden = true;
		ring.classList.add("done");
		setTimeout(() => shown(false), 1500);
	};
	// What this browser has already: the kernel kept, and which pieces of
	// the seed.
	const held = (async () => {
		const cache = await caches.open(CACHE);
		for (const req of await cache.keys()) {
			const u = new URL(req.url);
			if (u.origin + u.pathname === key) add(Number(u.searchParams.get("piece")));
			else if (u.href === kkey) kgot = km.size;
		}
	})();
	// The ring and the bar from the start, while anything is missing (the
	// kernel comes before the boot, the guest's boot reads count): drawn
	// each second until both are whole, then faded out.
	const watch = async () => {
		await held;
		if (whole()) return;
		show();
		shown(true);
		tick = setInterval(() => {
			show();
			if (!whole()) return;
			clearInterval(tick);
			finished();
		}, 1000);
	};
	const run = async () => {
		await held;
		for (let p = 0; p < n; p++) {
			while (!have.has(p)) {
				// 204: kept; 503: it gave way to the guest (asked again:
				// sw.js waits for the guest); 504: the network failed (asked
				// again a little later); else Hugging Face's answer, which
				// sw.js told the page of (gone, refused): the load stops.
				const r = await fetch(`load?piece=${p}`).catch(() => null);
				if (r?.status === 204) add(p);
				else if (!r || r.status === 504) await sleep(5000);
				else if (r.status !== 503) throw new Error(`piece ${p}: HTTP ${r.status}`);
			}
		}
		if (!pin.complete) await pins("readwrite", (s) => done(s.put({ ...pin, complete: true }, "seed")));
		console.log(`the disk's load: the seed is whole in this browser (${n} pieces)`);
	};
	const load = {
		started: false,
		start() {
			if (load.started) return;
			load.started = true;
			run().catch((e) => {
				console.warn(`the disk's load stopped: ${e.message}`);
				load.stop();
			});
		},
		// (Stopped: a load that can't go on, or a boot that failed, shows
		// no progress; the status says why.)
		stop() {
			clearInterval(tick);
			shown(false);
		},
	};
	void watch();
	return load;
}

// --- The boot -------------------------------------------------------------
async function boot() {
	const [pin] = await Promise.all([pinned(), controlled(), vtLoaded]);
	if (!pin.directory)
		return cannot("This browser's Fluffy was pinned by an older version of this page, which can't boot it. Factory reset deletes it, with its data disk, and boots the newest.");
	void unpinnedDropped(pin);
	void storageWatched();
	// The data disk claimed before anything touches it; asked when another
	// tab has it (and maybe waiting here).
	const mine = await claim();
	holds = !!mine;
	// The pinned SDK, by sw.js: its web entry and what it imports.
	say("Loading the SDK...");
	const { checkSupport, createKernel, dataDiskInfo, decodeSnapshot, encodeSnapshot, isMobile, opfsAvailable } = await import(new URL("sdk/js/web.js", location.href).href);
	const support = await checkSupport();
	if (!support.ok) throw new Error(`this browser can't run it: ${support.problems.join("; ")}`);
	const version = `${pin.manifest.seed.sha256.slice(0, 16)}-${pin.manifest.template.sha256.slice(0, 16)}`;

	// The data disks of other seeds: of no use with this one.
	for (const db of await indexedDB.databases?.() ?? [])
		if (db.name?.startsWith(`kwdisk:${STORE}-`) && db.name !== `kwdisk:${STORE}-${version}`)
			await new Promise((gone) => { const q = indexedDB.deleteDatabase(db.name); q.onsuccess = q.onerror = q.onblocked = gone; });

	// The ring from here: the kernel's download, then the seed's.
	const load = loading = diskLoad(pin);
	const template = await fetchPinned(file(pin, "template"), "the data disk's template");
	const kernel = await fetchPinned(file(pin, "kernel"), "the kernel");
	// The tab with the disk keeps it in OPFS (moved there first if the page
	// before kept it in IndexedDB); one without it, or a browser that
	// refuses OPFS (a private window), runs a copy of the template in
	// memory.
	const opfs = mine && await opfsAvailable();
	if (opfs) await moved(version, dataDiskInfo);
	const disks = [
		{ kind: "http", url: file(pin, "seed").url, readOnly: true },
		opfs ? { kind: "data", template, name: STORE, version, backend: "opfs" }
			: { kind: "data", template, name: STORE, version, mode: "snapshot", snapshotLimit: -1 },
	];

	const start = (restore) => createKernel({
		worker: true,
		kernel,
		initrd: null,
		cmdline: CMDLINE,
		disks,
		net: { kind: "net", backend: { kind: "wisp", servers: [wisp] } },
		consoleSize: { cols, rows },
		restore,
		transferRestore: true,
		log: (m) => console.log(m),
	});
	// A session saved here resumes, with its screen, if it ran on this
	// pin; the SDK refuses it if the data disk was written after it (a tab
	// that went on, then was closed before it deleted its session), and
	// the machine boots.  Either way it is used up: the guest writes its
	// disks from here on.  Only the tab with the data disk has one.
	let vm, resumed = null;
	const saved = opfs ? await session("readonly", (s) => done(s.get("meta"))).catch(() => null) : null;
	if (saved?.ran === ranOn(pin)) {
		say("Resuming...");
		try {
			const bytes = await session("readonly", (s) => done(s.get("bytes")));
			hist.innerHTML = saved.hist;
			histRows = [...hist.children].reduce((n, b) => n + Number(b.dataset.n), 0);
			vt.restore(saved.screen);
			vt.resize(cols, rows, cell.getBoundingClientRect().width / 100, parseFloat(getComputedStyle(out).lineHeight));
			draw(true);
			vm = await start(decodeSnapshot(new Uint8Array(await bytes.arrayBuffer())));
			resumed = new Date(saved.saved);
		} catch (e) {
			console.warn(`the saved session did not resume: ${e.message}`);
			hist.textContent = "";
			histRows = 0;
			vt.write(new TextEncoder().encode("\x1bc"));
			draw(true);
		}
	} else if (saved) {
		console.warn("the saved session ran on another pin: not resumed");
	}
	if (saved) await forget().catch(() => {});
	if (!vm) {
		say("Booting...", "green");
		vm = await start();
	}
	// The disk's load, once the guest has printed its login prompt (or
	// resumed: it has, before), or a minute after the start (a guest that
	// prints none): the guest's boot reads first.
	const heard = new TextDecoder();
	let tail = "";
	vm.onOutput((b) => {
		put(b);
		if (load.started) return;
		tail = (tail + (typeof b === "string" ? b : heard.decode(b, { stream: true }))).slice(-64);
		if (tail.includes("login:")) load.start();
	});
	setTimeout(() => load.start(), 60000);
	write = (s) => vm.write(s);
	reply = (b) => vm.write(new TextDecoder().decode(b));
	// (A resumed machine is told the size of this page's console.)
	resize = (c, r) => vm.resize(c, r);
	resize(cols, rows);
	touched = !!resumed;
	if (resumed) load.start();
	// What the worker made of the data disk: kept (OPFS), or in memory.
	const data = vm.disks.find((d) => d.index === 1);
	const kept = opfs && !!data?.persistent;
	const disk = kept ? (mine === "handed" ? "the other tab has closed: this tab has the data disk now, kept in this browser" : "the data disk is kept in this browser")
		: `the data disk is in memory only (${!mine ? "open in another tab: this tab's changes are lost when it closes"
			: !opfs ? "this browser refused OPFS, the files the page keeps it in"
			: data?.notice ?? "not kept"})`;
	// What this browser keeps of the site (the data disk, a session) kept
	// under storage pressure too, where it grants that (Chrome decides by
	// itself; Firefox asks).
	if (kept) navigator.storage?.persist?.().catch(() => {});
	const was = resumed ? `resumed the session saved ${resumed.toLocaleString()}; ` : "";
	let state = "Running";
	const show = () => say(`${state}: ${was}${disk}.`, state === "Running" ? "green" : "yellow");
	show();
	let running = true;

	// Suspending: the machine saved (vm.snapshot's commit, while the
	// kernel waits at its snapshot point, its disks flushed), then held
	// there (vm.snapshot's hold): `held` decides, "continue" (shown again:
	// it goes on, and the session is deleted, stale from its first write)
	// or "stop" (held too long: its memory freed, and the next show
	// reloads the page, which resumes it).  A session not stored (an
	// aborted transaction, no room), or refused (a task of the guest's
	// that didn't park: the SDK's EBUSY), leaves the machine running, and
	// is tried again a second later while the tab stays hidden, three
	// times in all.  Not done when the tab closes: the browser gives a
	// page going away no time to save tens of MiB (upstream's session.ts).
	let suspending = null, held = null;
	const HOLD_MS = 10 * 60 * 1000;
	const suspend = (tries = 1) => {
		state = "Suspending";
		show();
		let went = false;
		suspending = vm.snapshot({
			commitTimeoutMs: 20000,
			commit: async (snap, signal) => {
				const meta = { ran: ranOn(pin), saved: Date.now(), hist: hist.innerHTML, screen: vt.snapshot() };
				const bytes = new Blob([encodeSnapshot(snap)]);
				await session("readwrite", (s) => { s.put(bytes, "bytes"); s.put(meta, "meta"); });
				// Stored too late: the machine ran on past it.
				if (signal.aborted) {
					await forget().catch(() => {});
					throw signal.reason;
				}
			},
			hold: () => new Promise((decide) => {
				went = document.visibilityState === "visible";
				if (went) return decide("continue");
				state = "Suspended";
				show();
				const t = setTimeout(() => { held = null; decide("stop"); }, HOLD_MS);
				held = () => { clearTimeout(t); held = null; went = true; decide("continue"); };
			}),
		}).then(() => {
			// The kernel went on (shown again): its session is stale.
			if (went) {
				state = "Running";
				show();
				return forget();
			}
		}, (e) => {
			console.warn(`not suspended (try ${tries}): ${e.message}`);
			if (running) {
				state = "Running";
				show();
			}
			// (Refused for good: its writes asked to reach the data disk, as
			// a desktop's.)
			setTimeout(() => {
				if (!running || suspending || document.visibilityState !== "hidden") return;
				if (tries < 3) suspend(tries + 1);
				else vm.sync().catch(() => {});
			}, 1000);
		}).finally(() => { suspending = null; });
	};
	// A phone hides a tab and may close it at any time: suspended at once
	// (while running, not already, and worth keeping: typed into, or
	// resumed; a machine nobody used boots again in seconds; and kept: a
	// machine on a copy in memory has no disk to resume on).  A desktop's
	// hidden tab runs on (a build left running is the user's work): its
	// writes are asked to reach the data disk (the guest's sync).  Shown
	// again: a held machine goes on; a stopped one resumes, by a reload.
	const mobile = isMobile();
	addEventListener("visibilitychange", () => {
		if (document.visibilityState === "hidden") {
			if (mobile && kept && running && touched && !suspending) suspend();
			else if (running && !suspending) vm.sync().catch(() => {});
		} else if (held) held();
		else if (!running && state === "Suspended") location.reload();
	});
	// Leaving a desktop's machine the user typed into, while it runs and
	// isn't saved: the browser asks first (its own words; phones mostly
	// don't ask).
	addEventListener("beforeunload", (e) => {
		if (!mobile && running && touched && !held) e.preventDefault();
	});
	// A page left (a reload too) stops its kernel: kept running in the
	// back/forward cache, each load's 2 GiB machine stayed, and Chrome's
	// fifth load in a tab hung.  A held machine's session is stored; any
	// other loses what it hadn't written (about its last two seconds).
	addEventListener("pagehide", () => { vm.stop().catch(() => {}); });
	// Stop and Restart ask the guest (its poweroff and reboot, nitro's:
	// services stopped, the disk synced and unmounted), and if it hasn't
	// gone in 30 s, the machine is stopped as a reload would (its writes
	// asked to reach the disk first).  The kernel's exit says which: a
	// restart (2, the guest's reboot, also typed in the console) boots
	// again by a reload; any other stops.
	powered(true);
	const ask = (program) => {
		showMenu(false);
		powered(false);
		say(program === "reboot" ? "Restarting..." : "Stopping...");
		vm.exec(`/sw/nitro/bin/${program}`, [], { user: "root" }).catch(() => {});
		setTimeout(() => { if (running) vm.sync().catch(() => {}).finally(() => vm.stop({ code: program === "reboot" ? 2 : 0, reason: "not stopped by the guest in 30 s" }).catch(() => {})); }, 30000);
	};
	item("stop").addEventListener("click", () => ask("poweroff"));
	item("restart").addEventListener("click", () => ask("reboot"));
	vm.exited.then((x) => {
		running = false;
		powered(false);
		if (state === "Suspended") say("Suspended: saved in this browser; it resumes when the tab is shown.", "yellow");
		else if (x.code === 2) {
			say("Restarting...");
			location.reload();
		} else say(x.code === 0 || x.code === 1 ? "Stopped. Start boots it again." : `Stopped (${x.reason ?? x.code}). Start boots it again.`, "red");
	});
	// The Factory reset (below), in the tab with the data disk: another
	// tab may have it open.  The machine stopped first, so that no file of
	// the disk is still open in the worker.
	halt = async () => {
		running = false;
		await vm.stop().catch(() => {});
	};
	reset.hidden = !mine;
	kbd.focus();
}

// Factory reset (the user, 2026-12-15: "we will give a factory reset
// option that loads latest"; its name, 2026-12-16: "Maybe call it
// Factory Reset"): this browser's Fluffy deleted, the pin, the data disk
// (OPFS, and any IndexedDB copy) and a saved session, then a reload,
// which pins the newest seed.json's seed, kernel and SDK.  Offered in the
// tab with the data disk (holds): by the running machine's, or when the
// pinned seed can't boot (cannot, below).  halt: the machine stopped
// first, if there is one.
let halt = async () => {}, holds = false;
reset.addEventListener("click", async () => {
	showMenu(false);
	if (!confirm("Factory reset? This deletes Fluffy from this browser, its data disk and everything on it, and boots the newest version.")) return;
	reset.disabled = true;
	powered(false);
	say("Resetting...");
	await halt();
	try {
		await factoryReset();
	} catch (e) {
		say(`Factory reset failed: ${e.message}. Start boots it again.`, "red");
		item("start").disabled = false;
		return;
	}
	location.reload();
});
// The pinned seed can't boot (a pin of before 2026-12-18; its directory
// deleted, a year after its publish): why, said with the menu open, and
// the Factory reset offered in the tab that holds the data disk, or finds
// it free (and takes it).  The machine, if one runs, runs on until it is
// reset or stopped: what it has read stays.
let why = null;
async function cannot(msg) {
	loading?.stop();
	why = msg;
	say(msg, "red");
	item("start").disabled = false;
	holds ||= !!(await lockIfFree());
	if (holds) reset.hidden = false;
	else say(`${msg} Fluffy is open in another tab: reset it there.`, "red");
	showMenu(true);
}
// What sw.js tells: a pinned file it fetched for good (the disk's load
// counts it); the pinned directory gone (a 404); an answer refused, its
// ETag not its seed.json's (a file changed under its name).
navigator.serviceWorker?.addEventListener("message", ({ data: m }) => {
	if (m?.t === "piece") pieces.forEach((f) => f(m.key, m.piece));
	else if (m?.t === "bytes") kernelBytes.forEach((f) => f(m.key, m.got));
	else if (m?.t === "gone" && !why) void cannot("This disk's seed is no longer published. Factory reset deletes Fluffy from this browser, with its data disk, and boots the newest.");
	else if (m?.t === "refused") {
		why ??= `${m.url} was refused: its ETag is ${m.etag}, not "${m.want}" as its seed.json says.`;
		say(why, "red");
	}
});
navigator.serviceWorker?.startMessages();

// Site data deleted while the page is open (the user, 2026-12-20: "when
// they delete site data when the page is open, we should treat it like a
// factory reset.  Just total reload"): a connection to the pin's database
// held for the page's life.  The browser closes it unasked ("close") only
// when the storage under it goes (Clear site data, or the browser
// evicting it), and then the page reloads: a first visit, as after a
// Factory reset.  The page's own deletes (Factory reset, an old pin's)
// ask it to let go first ("versionchange"), and it does, reloading
// nothing.
async function storageWatched() {
	const q = indexedDB.open(PIN, 1);
	q.onupgradeneeded = () => q.result.createObjectStore("pin");
	const db = await done(q);
	db.onversionchange = () => db.close();
	db.onclose = () => location.reload();
}

// factoryReset: everything this page keeps in the browser, deleted.
async function factoryReset() {
	const del = (name) => new Promise((gone, failed) => {
		const q = indexedDB.deleteDatabase(name);
		q.onsuccess = q.onblocked = gone;
		q.onerror = () => failed(q.error);
	});
	for (const db of await indexedDB.databases?.() ?? [])
		if (db.name?.startsWith(`kwdisk:${STORE}-`)) await del(db.name);
	await del(PIN);
	await del(SESSION);
	const root = await navigator.storage.getDirectory();
	// The lane's disks only: kwdisk/<STORE>-*/ (the other lane's are its own).
	const dir = await root.getDirectoryHandle("kwdisk").catch((e) => { if (e.name !== "NotFoundError") throw e; });
	for await (const name of dir?.keys() ?? [])
		if (name.startsWith(`${STORE}-`)) await dir.removeEntry(name, { recursive: true });
}
boot().catch((e) => { console.error(e); loading?.stop(); if (!why) say(`Failed: ${e.message}`, "red"); item("start").disabled = false; });
