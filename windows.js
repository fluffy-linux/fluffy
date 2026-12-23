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
import { frames, nameOf } from "./frames.js";
import { gestures } from "./gestures.js";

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

// A mouse and a keyboard, or a finger: how the windows and the console share
// the screen.  (Asked each time: a tablet gets a mouse, and loses it.)
const desktop = () => matchMedia("(hover: hover) and (pointer: fine)").matches;

// windows(vm, { layer, list, power, console }): the relay awaited, and its
// apps shown in `layer`, an element over the console.  On a desktop the
// windows float over the console, which is theirs where they aren't; on a
// phone, too small for both, the layer covers it while a window is in
// front.  `list`, in the menu of `power`, gets a button for the console
// and one for each window, to switch between them and to bring a minimized
// one back.  A window has the size its app chooses, and a frame unless its
// app draws one: frames.js, moved, resized and closed by it, and by touch
// (gestures.js).  console() gives the keyboard back to the console.
export function windows(vm, { layer, list, power, console: toConsole }) {
	const listener = vm.vsock.listen(PORT);
	let wl = null;
	// The windows seen, by their keys, so that a new one is known.
	const known = new Set();
	// The key of the window in front: the last one with the keyboard (a tap
	// beside a small one takes that from it, and it is in front still).
	let last = null;
	const inFront = () => {
		const all = wl.view.windows().filter((w) => !w.minimized);
		return all.find((w) => w.key === last) ?? all.at(-1);
	};
	const frame = frames(() => wl, layer, power);
	const stopGestures = gestures(() => wl, layer, frame, inFront);
	// The room for windows, told to the apps: a maximized one leaves the
	// strip with the power button free (index.html's --strip), for its title.
	const room = () => {
		const strip = parseFloat(getComputedStyle(layer).getPropertyValue("--strip"));
		wl.engine.setBounds(layer.clientWidth, layer.clientHeight - strip);
	};
	// A window new, or the layer another size (a phone turned, its keyboard
	// opened): the window whole in the layer where it fits; and one larger
	// than the layer asked, once, to be no larger.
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
			if (first && (e.offsetWidth > W || e.offsetHeight > H)) wl.engine.requestResize(w.conn, w.surface, Math.min(e.offsetWidth, W), Math.min(e.offsetHeight, H));
			// (On a desktop from the right, where the console's lines seldom
			// reach, each new one a step down and to the left.)
			const step = 32 * (first ? opened++ % 6 : 0);
			const [x, y] = first && desktop() ? [W - e.offsetWidth - 48 - step, 80 + step] : [e.offsetLeft, e.offsetTop];
			if (first || (turned && !frame.moving())) frame.place(w, Math.max(0, Math.min(x, W - e.offsetWidth)), Math.max(0, Math.min(y, H - e.offsetHeight)));
		}
	});
	sized.observe(layer);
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
	const button = (text, checked, act) => {
		const b = document.createElement("button");
		b.type = "button";
		b.setAttribute("role", "menuitemradio");
		b.setAttribute("aria-checked", String(checked));
		b.textContent = text;
		b.addEventListener("click", act);
		return b;
	};
	const changed = () => {
		if (!wl) return;
		const all = wl.windows();
		let isNew = false;
		for (const w of all) {
			if (known.has(w.key)) continue;
			known.add(w.key);
			isNew = true;
			sized.observe(wl.view.windows().find((v) => v.key === w.key).element);
		}
		for (const k of known) if (!all.some((w) => w.key === k)) known.delete(k);
		if (isNew) front(true);
		else if (!all.some((w) => !w.minimized)) front(false);
		list.hidden = !all.length;
		last = all.find((w) => w.focused)?.key ?? last;
		const top = layer.hidden ? undefined : all.find((w) => w.key === inFront()?.key);
		for (const w of wl.view.windows()) {
			frame.dress(w);
			// (On a phone the one in front keeps its look without the keyboard.)
			w.element.classList.toggle("front", desktop() ? wl.input.focused(w.conn, w.surface) : w.key === top?.key);
		}
		list.replaceChildren(button("Console", layer.hidden, () => { front(false); changed(); }),
			...all.map((w) => button(nameOf(w), w === top, () => { front(true); w.raise(); changed(); })));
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
			// Apps that let the compositor draw their frame are told it does.
			decorations: "server",
			// An app asks to be moved or resized by the pointer on it, or
			// Alt is down as it is pressed.
			interactive(ev, press) {
				frame.pull(wl.view.window(ev.conn, ev.surface), press, ev.edges);
				return true;
			},
			onEvent(e) {
				if (e.type === "error") console.warn(`wayland: ${e.detail}`);
				if (e.type === "commit") frame.commit(e);
			},
		});
		room();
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
		sized.disconnect();
		stopGestures();
		listener.close();
		layer.hidden = list.hidden = true;
	};
}
