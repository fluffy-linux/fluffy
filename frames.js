// The windows' frames, and what moves windows (windows.js; the user,
// 2026-12-23: "Desktop has a different set of input devices and expects a
// normal Window manager.  Mobile has different expectations, but probably
// at least a window border").
//
// A frame is a border and a title bar: the app's title, dragged to move
// the window, double-clicked to maximize it, and its buttons, minimize,
// maximize and close.  The border's outside resizes, by its edges and
// corners.  With a finger for a pointer the title is only a handle, thin
// and without a name: dragged the same, and tapped for the buttons
// (handle.js); and the outside is wider.
//
// Every window has a frame on a phone, but for one that fills the screen.  With a mouse only one whose
// app draws none: an app that lets the compositor draw it says so
// (xdg-decoration: Qt, foot, SDL, Chromium), and one that says nothing is
// taken by what it shows.  An app that draws its own (GTK) tells its
// window's box from the shadow or the title bar around it, so the box isn't
// its surface's; one whose box is just its surface (hello-wayland) draws
// none.

import { handle, ICONS } from "./handle.js";

// What stays in the layer of a window moved out of it, to take it back by.
const REACH = 48;
// A press on a maximized window's title that goes this far takes it along.
const PULL = 8;
// The edges, as xdg_toplevel numbers them, and each one's or two's cursor.
const TOP = 1, BOTTOM = 2, LEFT = 4, RIGHT = 8;
const CURSOR = { 1: "ns", 2: "ns", 4: "ew", 8: "ew", 5: "nwse", 10: "nwse", 9: "nesw", 6: "nesw" };

const clamp = (x, lo, hi) => Math.round(Math.min(Math.max(x, lo), hi));

// A mouse, or a finger: the primary pointer, as it is at the moment (a
// tablet gets a mouse, and loses it).  index.html's CSS asks the same.
export const desktop = () => matchMedia("(hover: hover) and (pointer: fine)").matches;

// (An app that sets no title has its key for one, wland's.)
export const nameOf = (w) => (w.title === w.key ? w.appId : w.title) || "Untitled window";

// frames(wl, layer, icons, type): the frames of wl()'s windows in layer, a
// minimized one going to its icon (bubbles.js).  type() opens the phone's
// keyboard, or closes it.
export function frames(wl, layer, icons, type) {
	// Window elements whose apps seem to draw no frame, and those that do.
	const plain = new WeakSet(), own = new WeakSet();
	// The drag that moves its window: the latest.  (A second finger's takes
	// the window from the first one's.)
	let now = null;

	const head = (w) => w.element.querySelector(":scope > .frame:not([hidden]) .title")?.offsetHeight ?? 0;
	const front = (w) => {
		wl().view.raise(w.conn, w.surface);
		wl().input.focus(w.conn, w.surface);
	};

	// place(w, left, top): the window there, REACH of it in the layer, its
	// title bar never above; the compositor told, which keeps the app's
	// menus on the screen.
	const place = (w, left, top) => {
		const e = w.element;
		left = clamp(left, REACH - e.offsetWidth, layer.clientWidth - REACH);
		top = clamp(top, head(w), layer.clientHeight - REACH);
		e.style.left = `${left}px`;
		e.style.top = `${top}px`;
		wl().engine.setWindowPosition(w.conn, w.surface, left, top);
	};

	// drag(w, left, top): w moved and resized from where it is, by
	// to(x, y, wider, taller).  Of what it grows, the shares left and top
	// (0 to 1) go to its left and its top.  Its app decides its size, so it
	// is placed by the size it has, not by the one asked for: the edges that
	// should stay do while the app answers, and if it doesn't.
	const drag = (w, left = 0, top = 0) => {
		const e = w.element, was = { x: e.offsetLeft, y: e.offsetTop, w: e.offsetWidth, h: e.offsetHeight };
		const size = (was, d, min, max, all) => clamp(was + d, min || 96, max || Math.max(all, was));
		let asked = `${was.w}x${was.h}`, want = asked, last = null;
		const me = now = {
			to(x, y, wider = 0, taller = 0) {
				last = [x, y, wider, taller];
				if (now !== me || !wl() || wl().view.window(w.conn, w.surface)?.maximized) return;
				const width = wider ? size(was.w, wider, w.minW, w.maxW, layer.clientWidth) : was.w;
				const height = taller ? size(was.h, taller, w.minH, w.maxH, layer.clientHeight) : was.h;
				// (One request a frame.)
				if (want === asked && want !== `${width}x${height}`) {
					requestAnimationFrame(() => {
						asked = want;
						wl()?.engine.requestResize(w.conn, w.surface, ...want.split("x").map(Number));
					});
				}
				want = `${width}x${height}`;
				place(w, was.x + x - (e.offsetWidth - was.w) * left, was.y + y - (e.offsetHeight - was.h) * top);
			},
			again() { if (last) me.to(...last); },
			going: true,
			// (The app's last answers are still to come, a slow one's late.)
			end() {
				me.going = false;
				setTimeout(() => { if (now === me) now = null; }, 2000);
			},
		};
		return me;
	};

	// pull(w, press, edges): w moved, or resized by its edges, with the
	// pointer that pressed, until its release.
	const pull = (w, press, edges = 0) => {
		const from = { x: press.clientX, y: press.clientY };
		// (A maximized window comes off the top with the same part of its
		// title under the pointer.)
		const d = drag(w, edges ? +!!(edges & LEFT) : (from.x - w.element.offsetLeft) / w.element.offsetWidth, +!!(edges & TOP));
		let held = w.maximized;
		const move = (e) => {
			if (e.pointerId !== press.pointerId) return;
			const x = e.clientX - from.x, y = e.clientY - from.y;
			if (edges) return d.to(0, 0, edges & LEFT ? -x : edges & RIGHT ? x : 0, edges & TOP ? -y : edges & BOTTOM ? y : 0);
			if (held && Math.hypot(x, y) < PULL) return;
			if (held) wl().engine.setMaximized(w.conn, w.surface, false);
			held = false;
			d.to(x, y);
		};
		// (wland's hold on the pointer: no app sees it until its release, or
		// whatever else ends it.)
		const grab = wl().input.grab(press.pointerId, { onEnd() {
			removeEventListener("pointermove", move);
			document.body.style.cursor = "";
			d.end();
		} });
		if (!grab.active || w.fullscreen || (edges && w.maximized)) return;
		front(w);
		document.body.style.cursor = edges ? `${CURSOR[edges]}-resize` : "";
		addEventListener("pointermove", move);
	};

	const edgesAt = (f, e) => {
		const r = f.getBoundingClientRect(), x = e.clientX - r.left, y = e.clientY - r.top, rim = f.firstChild.offsetLeft + 1;
		const at = (near) => (y < near ? TOP : y > r.height - near ? BOTTOM : 0) | (x < near ? LEFT : x > r.width - near ? RIGHT : 0);
		// (On an edge; and near its end, on the corner.)
		return at(rim) && at(2 * rim + 4);
	};

	const minimize = async (w) => {
		const r = w.element.getBoundingClientRect(), p = icons.at(w.key);
		const still = matchMedia("(prefers-reduced-motion: reduce)").matches;
		await w.element.animate({ transformOrigin: ["0 0", "0 0"], transform: ["none", `translate(${p.left - r.left}px, ${p.top - r.top}px) scale(${p.width / r.width}, ${p.height / r.height})`], opacity: [1, 0.2] }, { duration: still ? 0 : 200, easing: "ease-in" }).finished;
		wl()?.wm.minimize(w.conn, w.surface);
	};

	const maximize = (w) => { front(w); wl().engine.setMaximized(w.conn, w.surface, !w.maximized); };
	const close = (w) => wl().engine.close(w.conn, w.surface);
	const buttons = handle(layer, { min: (w) => void minimize(w), max: maximize, close, type: (w) => { front(w); type(); } });

	const make = (key) => {
		const f = document.createElement("div");
		f.className = "frame";
		f.innerHTML = `<div class="box"><div class="title"><span></span><button type="button" tabindex="-1" class="min" title="Minimize">${ICONS.min}</button><button type="button" tabindex="-1" class="max" title="Maximize">${ICONS.max}</button><button type="button" tabindex="-1" class="close" title="Close">${ICONS.close}</button></div></div>`;
		const win = () => wl()?.view.windows().find((w) => w.key === key);
		// The last press: where, and whether the buttons were there already
		// (it puts them away).
		let press = null;
		// (The keyboard stays where wland put it.)
		f.addEventListener("mousedown", (e) => e.preventDefault());
		f.addEventListener("pointerdown", (e) => {
			if (e.button || e.target.closest("button")) return;
			press = { x: e.clientX, y: e.clientY, open: buttons.open() };
			const edges = e.target.closest(".title") ? 0 : edgesAt(f, e);
			// (An edge's cursor lasts as long as its drag; and a title's clicks
			// are the title's.)
			(edges ? f : e.target).setPointerCapture(e.pointerId);
			pull(win(), e, edges);
		});
		f.addEventListener("pointermove", (e) => {
			if (!e.buttons) f.style.cursor = e.target.closest(".title") ? "" : `${CURSOR[edgesAt(f, e)]}-resize`;
		});
		const title = f.querySelector(".title");
		title.addEventListener("dblclick", (e) => { if (desktop() && !e.target.closest("button")) maximize(win()); });
		title.addEventListener("click", (e) => {
			if (desktop() || press.open || Math.hypot(e.clientX - press.x, e.clientY - press.y) > PULL) return;
			buttons.show(win(), title, f.classList.contains("fixed"));
		});
		f.querySelector(".min").addEventListener("click", () => void minimize(win()));
		f.querySelector(".max").addEventListener("click", () => maximize(win()));
		f.querySelector(".close").addEventListener("click", () => close(win()));
		return f;
	};

	return {
		place, drag, pull, front,
		// A window is another size: the one dragged, perhaps.
		resized: () => now?.again(),
		moving: () => !!now?.going,
		// A window's commit, while it floats: whether its app draws a frame.
		// (Once seen to, it does: a tiled window may have no shadow.)
		commit(ev) {
			const w = wl()?.view.window(ev.conn, ev.surface);
			if (!w || own.has(w.element) || w.maximized || w.fullscreen) return;
			const g = ev.geometry, whole = !g.x && !g.y && g.width === ev.logicalWidth && g.height === ev.logicalHeight;
			if (whole && plain.has(w.element)) return;
			(whole ? plain : own).add(w.element);
			this.dress(w);
		},
		// The window's frame as the window is now.
		dress(w) {
			const e = w.element;
			let f = e.querySelector(":scope > .frame");
			if (!f) e.prepend(f = make(w.key));
			f.hidden = desktop() && !w.decorated && (!plain.has(e) || own.has(e));
			f.querySelector("span").textContent = nameOf(w);
			f.classList.toggle("fixed", !!w.maxW && w.minW === w.maxW && w.minH === w.maxH);
			e.classList.toggle("maximized", w.maximized);
		},
	};
}
