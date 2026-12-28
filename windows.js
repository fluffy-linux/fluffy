// The guest's Wayland apps as windows of the page (the user, 2026-12-22:
// "Wayland compositor for try fluffy"), over the console.
//
// The compositor is wland (github.com/pithings/wland, MPL-2.0 and MIT:
// wland/, sw/wland's, its TypeScript type-stripped and its core as
// WebAssembly), on this thread.  In the guest an app connects to wland's
// relay, wlandr (sw/wland's part wland-relay), as to any compositor, on a
// Unix socket; the relay connects here on vsock, PORT, when the first app
// does, and brings the apps' requests.  Their pixels stay in the guest's
// memory: the relay names each buffer (/dev/kwshm), and the compositor
// reads it by that name (vm.shm, createKernel's shm).
//
// The first connection loads wland: a page whose guest runs no Wayland
// app never does.  How the two meet is Unkernel's own page's way
// (web/src/wayland.ts and wayland/buffers.ts, MIT, Pooya Parsa), with
// wland's own window manager instead of a desktop's.
import { bubbles } from "./bubbles.js";
import { finger } from "./finger.js";
import { desktop, frames, nameOf } from "./frames.js";
import { ICONS } from "./handle.js";
import { keyboard } from "./keyboard.js";

const PORT = 1023;

// The compositor's access to the apps' buffers.  In place where this
// thread sees the kernel's memory; else, as with the kernel in a worker on
// one CPU, each damaged span of a frame is a read by the worker, all of
// them asked for at once.
function buffers(shm) {
	// The page list is being replaced or withdrawn: read() says which.
	const again = (e) => e.code === "EAGAIN";
	const readv = (f, reads) => {
		if (f.inPlace) {
			try {
				for (const r of reads) f.readSync(r.offset, r.dst.length, r.dst);
				return;
			} catch (e) {
				if (!again(e)) throw e;
			}
		}
		return Promise.all(reads.map(async (r) => { r.dst.set(await f.read(r.offset, r.dst.length)); })).then(() => {});
	};
	return {
		async open(h) {
			if (h.kind !== "kwshm") throw new Error(`a ${h.kind} buffer: the relay must run with --buffers kwshm`);
			const f = await shm.openId(h.id);
			if (f.size === h.size) return f;
			void f.close();
			throw new Error(`buffer ${h.id}: ${f.size} bytes, the relay says ${h.size}`);
		},
		close(f) { void f.close(); },
		view(f, offset, length) {
			if (!f.inPlace) return null;
			try {
				return f.views(offset, length);
			} catch (e) {
				if (again(e)) return null;
				throw e;
			}
		},
		readv,
		read: (f, offset, dst) => readv(f, [{ offset, dst }]),
	};
}

// windows(vm, { layer, console, bar }): the relay awaited, and its apps shown in
// `layer`, an element over the console, which is seen and used where no
// window is.  A window has the size its app chooses, and a frame unless its
// app draws one: frames.js, moved, resized and closed by it, and minimized
// to an icon (bubbles.js).  One that fills the screen, as a whole desktop in
// its own compositor does, changes places with the console: the one behind
// is an icon (the user, 2026-12-23: "maybe we just display the console as a
// "minimized window" and when console is active the desktop is a "minimized
// window"").  console() gives the keyboard back to the console, whose scroll
// bar is bar pixels wide.
export function windows(vm, { layer, console: toConsole, bar = 0 }) {
	const listener = vm.vsock.listen(PORT);
	let wl = null;
	// The windows seen, by their keys, so that a new one is known.
	const known = new Set();
	const icons = bubbles(layer, bar);
	let typing = null;
	const type = () => typing();
	const frame = frames(() => wl, layer, icons, type);
	// The room for windows, told to the apps: a maximized one leaves the
	// strip with the power button free (index.html's --strip), for its title.
	const room = () => {
		const strip = parseFloat(getComputedStyle(layer).getPropertyValue("--strip"));
		wl.engine.setBounds(layer.clientWidth, layer.clientHeight - strip);
	};
	// A window new, or the layer another size (a phone turned, its keyboard
	// opened): the window whole in the layer where it fits; and one larger
	// than the layer asked, once, to be no larger (on a phone a little
	// smaller, its edges in reach).
	const met = new WeakSet();
	let opened = 0;
	const sized = new ResizeObserver((seen) => {
		if (!wl || layer.hidden) return;
		frame.resized();
		const turned = seen.some((r) => r.target === layer);
		if (turned) room();
		for (const w of wl.view.windows()) {
			const e = w.element, W = layer.clientWidth, H = layer.clientHeight;
			if (!e.offsetWidth || w.maximized || w.fullscreen) continue;
			const first = !met.has(e);
			met.add(e);
			const m = desktop() ? 0 : 48;
			if (first && (e.offsetWidth > W - m || e.offsetHeight > H - m)) wl.engine.requestResize(w.conn, w.surface, Math.min(e.offsetWidth, W - m), Math.min(e.offsetHeight, H - m));
			// (On a desktop from the right, where the console's lines seldom
			// reach, each new one a step down and to the left.)
			const step = 32 * (first ? opened++ % 6 : 0);
			const [x, y] = first && desktop() ? [W - e.offsetWidth - 48 - step, 80 + step] : [e.offsetLeft, e.offsetTop];
			if (first || (turned && !frame.moving())) frame.place(w, Math.max(0, Math.min(x, W - e.offsetWidth)), Math.max(0, Math.min(y, H - e.offsetHeight)));
		}
	});
	sized.observe(layer);
	let shown = 0;
	const changed = () => {
		if (!wl) return;
		const all = wl.windows();
		for (const w of all) {
			if (known.has(w.key)) continue;
			known.add(w.key);
			sized.observe(wl.view.windows().find((v) => v.key === w.key).element);
		}
		for (const k of known) if (!all.some((w) => w.key === k)) known.delete(k);
		layer.hidden = !all.length;
		// (The console's icon where the full screen's was, or will be: one
		// place to tap, there and back.)
		const full = all.filter((w) => w.fullscreen && !w.minimized), key = full.at(-1)?.key;
		layer.classList.toggle("full", !!key);
		icons.sync([
			...all.filter((w) => w.minimized).map((w) => ({ key: w.key, place: w.key, name: nameOf(w), act: () => w.raise() })),
			...(key ? [{ key: `${key} console`, place: key, name: "Console", icon: ICONS.console, act: () => { for (const w of full) w.minimize(); } }] : []),
			...(key && !desktop() ? [{ key: "keyboard", place: "keyboard", name: "Keyboard", icon: ICONS.keyboard, act: type }] : []),
		], [...all.map((w) => w.key), "keyboard"]);
		for (const w of wl.view.windows()) {
			frame.dress(w);
			w.element.classList.toggle("front", wl.input.focused(w.conn, w.surface));
		}
		// The last one gone, the console has the keyboard again.  (Not a
		// phone's, which would open.)
		const were = shown;
		shown = all.filter((w) => !w.minimized).length;
		if (were && !shown && desktop()) toConsole();
	};
	const start = async (first) => {
		const W = await import("./wland/client.js");
		// The relay's connections, the first one already here: it dials
		// again after a drop (a resumed machine's are all reset).
		const conns = {
			async *[Symbol.asyncIterator]() {
				yield first;
				for (let c; (c = await listener.accept());) yield c;
			},
			close: () => listener.close(),
		};
		// (Shown while wland measures it: its size is the apps' screen.)
		layer.hidden = false;
		wl = await W.createWland({
			container: layer,
			// (Two of an app's pixels for one of the page's, at most: a
			// phone's three would be slow to draw.  And the same as long as
			// the page is open, as a whole desktop doesn't change its own.)
			scale: Math.min(Math.ceil(devicePixelRatio), 2),
			link: W.createStreamLink(conns),
			buffers: buffers(vm.shm),
			onWindowsChange: changed,
			// Apps that let the compositor draw their frame are told it does.
			decorations: "server",
			// (Alt+F9 to F11 are the apps': a desktop's window manager has
			// them for its own windows.)
			shortcuts: { keys: false },
			// An app asks to be moved or resized by the pointer on it, or
			// Alt is down as it is pressed.  (Alt and a press on one that
			// fills the screen are its own, a desktop's.)
			interactive(ev, press) {
				const w = wl.view.window(ev.conn, ev.surface);
				if (w?.fullscreen && ev.type === "alt-drag") return false;
				frame.pull(w, press, ev.edges);
				return true;
			},
			onEvent(e) {
				if (e.type === "error") console.warn(`wayland: ${e.detail}`);
				if (e.type === "commit") frame.commit(e);
			},
		});
		finger(wl.engine, (conn, surface) => !!wl.view.window(conn, surface)?.fullscreen);
		typing = keyboard(layer.querySelector(":scope > [contenteditable]"));
		room();
		changed();
	};
	void (async () => {
		const first = await listener.accept();
		if (first) await start(first);
	})().catch((e) => {
		// Nothing will serve the relay: its next dials refused, so that its
		// apps fail at once.
		console.error(`wayland: ${e.message}`);
		listener.close();
		layer.hidden = true;
	});
	return () => {
		wl?.dispose();
		wl = null;
		sized.disconnect();
		listener.close();
		layer.hidden = true;
	};
}
