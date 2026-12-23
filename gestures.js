// The windows' touch gestures (windows.js; the user, 2026-12-23: "Things
// should be floating at a default size not maximized.  It could be very
// simple to start.  Like three finger tap closes, two fingers
// resize/move").  One finger is the app's, always; so a window needs no
// frame of ours to be handled:
//
//   two fingers        move the window they are on, and resize it: the
//                      left edge goes with the left finger, the right with
//                      the right, top and bottom alike
//   three, a tap       ask it to close
//   one, where the     move it (a title bar an app draws, or the whole of
//   app asks           hello-wayland's window: xdg_toplevel.move)
//
// Fingers on none, on the window in front.  Apps decide their own sizes:
// one of a single size only moves, about the fingers' middle.
//
// A gesture takes its fingers from the app (wland's Input.grab: the app's
// own touch or press is cancelled), so none sees half of one.

// Fingers this little further apart than they started (CSS pixels, each
// way) only move the window: a move is never a slight resize.
const SLOP = 16;
// A tap: every finger down and up again within TAP_MS, none having gone
// further than SLOP.
const TAP_MS = 500;
// What stays in the layer of a window moved out of it, to take it back by.
const REACH = 48;

// place(wl, layer, w, left, top): the view's window w there, REACH of it in
// the layer, its top edge never above; the compositor told, which keeps the
// app's menus on the screen.
export function place(wl, layer, w, left, top) {
	const e = w.element, clamp = (x, lo, hi) => Math.round(Math.min(Math.max(x, lo), hi));
	left = clamp(left, REACH - e.offsetWidth, layer.clientWidth - REACH);
	top = clamp(top, 0, layer.clientHeight - REACH);
	e.style.left = `${left}px`;
	e.style.top = `${top}px`;
	wl.engine.setWindowPosition(w.conn, w.surface, left, top);
}

// gestures(wl, layer, front): layer's gestures, on wl's windows; front()
// gives the window in front.  {interactive: wland's option; resized: call
// it when a window has another size; active(); stop}.
export function gestures(wl, layer, front) {
	// The fingers down: pointer id -> where it is and where it started.
	const fingers = new Map();
	// The window two fingers (or one, the app asking) have hold of.
	let g = null;
	// Since the first finger: when it came, the most there were, whether
	// this can still be a tap, and the window it is on.
	let since = 0, most = 0, tap = false, on = null;

	const under = (target) => wl().view.windows().find((w) => w.element.contains(target));
	// Where fingers are: their middle, and how far apart each way.
	const where = (ids) => {
		const at = ids.map((id) => fingers.get(id)), xs = at.map((f) => f.x), ys = at.map((f) => f.y);
		const [l, r, t, b] = [Math.min(...xs), Math.max(...xs), Math.min(...ys), Math.max(...ys)];
		return { x: (l + r) / 2, y: (t + b) / 2, w: r - l, h: b - t };
	};
	const hold = (w, ids) => {
		for (const id of ids) wl().input.grab(id);
		// (One that fills the screen has nowhere to go.)
		if (!w || w.maximized || w.fullscreen) return;
		wl().view.raise(w.conn, w.surface);
		wl().input.focus(w.conn, w.surface);
		const e = w.element;
		g = { w, ids, from: where(ids), left: e.offsetLeft, top: e.offsetTop, width: e.offsetWidth, height: e.offsetHeight, asked: "", queued: false };
	};
	const follow = () => {
		const { w, ids, from } = g, e = w.element, now = where(ids);
		if (ids.length === 2) {
			const past = (d) => Math.sign(d) * Math.max(0, Math.abs(d) - SLOP);
			const size = (was, d, min, max, all) => Math.round(Math.min(Math.max(was + past(d), min || 96), max || Math.max(all, was)));
			const width = size(g.width, now.w - from.w, w.minW, w.maxW, layer.clientWidth);
			const height = size(g.height, now.h - from.h, w.minH, w.maxH, layer.clientHeight);
			// (One request a frame.)
			g.want = [width, height];
			if (!g.queued) {
				g.queued = true;
				const mine = g;
				requestAnimationFrame(() => {
					mine.queued = false;
					const [a, b] = mine.want;
					if (mine.asked === `${a}x${b}` || (mine.asked === "" && a === mine.width && b === mine.height)) return;
					mine.asked = `${a}x${b}`;
					wl()?.engine.requestResize(w.conn, w.surface, a, b);
				});
			}
		}
		// By the size the app has, not the one asked for: the window stays
		// under the fingers while it answers, or if it doesn't.
		place(wl(), layer, w, g.left + now.x - from.x - (e.offsetWidth - g.width) / 2, g.top + now.y - from.y - (e.offsetHeight - g.height) / 2);
	};

	// On window, after wland's own listeners: a finger wland hasn't seen
	// come down can't be grabbed.
	const down = (e) => {
		if (e.pointerType !== "touch" || !wl() || layer.hidden || !layer.contains(e.target)) return;
		if (!fingers.size) {
			since = e.timeStamp;
			most = 0;
			tap = true;
			on = null;
		}
		fingers.set(e.pointerId, { x: e.clientX, y: e.clientY, x0: e.clientX, y0: e.clientY });
		most = Math.max(most, fingers.size);
		on ??= under(e.target) ?? null;
		const ids = [...fingers.keys()];
		if (ids.length === 2) hold(on ?? front(), ids);
		else if (ids.length > 2) {
			wl().input.grab(e.pointerId);
			g = null;
		}
	};
	const move = (e) => {
		const f = fingers.get(e.pointerId);
		if (!f) return;
		f.x = e.clientX;
		f.y = e.clientY;
		if (Math.hypot(f.x - f.x0, f.y - f.y0) > SLOP) tap = false;
		if (g?.ids.includes(e.pointerId)) follow();
	};
	const up = (e) => {
		if (!fingers.delete(e.pointerId)) return;
		if (e.type === "pointercancel") tap = false;
		if (g?.ids.includes(e.pointerId)) g = null;
		if (fingers.size || !wl()) return;
		if (tap && most === 3 && e.timeStamp - since < TAP_MS) {
			const w = on ?? front();
			if (w) wl().engine.close(w.conn, w.surface);
		}
	};
	// (Fingers whose release went elsewhere.)
	const lost = () => { fingers.clear(); g = null; };
	const all = { pointerdown: down, pointermove: move, pointerup: up, pointercancel: up, blur: lost };
	for (const [type, f] of Object.entries(all)) addEventListener(type, f);
	return {
		// An app asks to be moved by the finger on it.  (A mouse's drags,
		// and a resize by an edge, are wland's.)
		interactive(ev, press) {
			if (ev.type !== "move" || press.pointerType !== "touch" || !fingers.has(press.pointerId)) return false;
			if (fingers.size === 1) hold(wl().view.window(ev.conn, ev.surface), [press.pointerId]);
			return true;
		},
		resized() { if (g) follow(); },
		active: () => !!g,
		stop() { for (const [type, f] of Object.entries(all)) removeEventListener(type, f); },
	};
}
