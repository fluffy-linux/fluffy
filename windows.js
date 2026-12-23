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

// windows(vm, { layer, list, phone, console }): the relay awaited, and its
// apps shown in `layer`, an element over the console, which is there while
// a window is in front.  `list` gets a button for the console and one for
// each window, to switch between them (the power button's menu: a phone
// has no room for a task bar); on a phone each window opens as large as
// the screen.  console() gives the keyboard back to the console.
export function windows(vm, { layer, list, phone, console: toConsole }) {
	const listener = vm.vsock.listen(PORT);
	let wl = null;
	// The windows seen, by their keys, so that a new one is known.
	const known = new Set();
	const front = (on) => {
		if (layer.hidden === !on) return;
		layer.hidden = !on;
		// Hidden, an app stops drawing, as one minimized does.
		for (const w of wl.windows()) w.setVisible(on);
		if (!on) {
			wl.input.blur();
			toConsole();
		}
	};
	const button = (text, pressed, act) => {
		const b = document.createElement("button");
		b.type = "button";
		b.setAttribute("role", pressed === undefined ? "menuitem" : "menuitemradio");
		if (pressed !== undefined) b.setAttribute("aria-checked", String(pressed));
		b.textContent = text;
		b.addEventListener("click", act);
		return b;
	};
	const changed = () => {
		if (!wl) return;
		const all = wl.windows();
		let opened = false;
		for (const w of all) {
			if (known.has(w.key)) continue;
			known.add(w.key);
			opened = true;
			if (phone) w.setMaximized(true);
		}
		for (const k of known) if (!all.some((w) => w.key === k)) known.delete(k);
		if (opened) front(true);
		else if (!all.length) front(false);
		list.hidden = !all.length;
		// The one in front can be closed here: not every app draws a
		// button for it.
		const name = (w) => w.title || w.appId || "Untitled window";
		const top = layer.hidden ? undefined : all.find((w) => w.focused);
		list.replaceChildren(button("Console", layer.hidden, () => { front(false); changed(); }),
			...all.map((w) => button(name(w), w === top, () => { front(true); w.raise(); changed(); })),
			...top ? [button(`Close ${name(top)}`, undefined, () => top.close())] : []);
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
			link: W.createStreamLink(conns),
			buffers: buffers(vm.shm),
			onWindowsChange: changed,
			onEvent(e) { if (e.type === "error") console.warn(`wayland: ${e.detail}`); },
		});
		layer.hidden = true;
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
		listener.close();
		layer.hidden = list.hidden = true;
	};
}
