// The windows' touch gestures (windows.js; the user, 2026-12-23: "It could
// be very simple to start.  Like three finger tap closes, two fingers
// resize/move").  One finger is the app's, or its title bar's:
//
//   two fingers        move the window they are on, and resize it: the
//                      left edge goes with the left finger, the right with
//                      the right, top and bottom alike
//   three, a tap       ask it to close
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

// gestures(wl, layer, frames, front): layer's gestures, on wl()'s windows,
// which frames moves; front() gives the window in front.  The answer stops
// them.
export function gestures(wl, layer, frames, front) {
	// The fingers down: pointer id -> where it is and where it started.
	const fingers = new Map();
	// What two fingers do to a window: which two, and its drag.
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
		frames.front(w);
		g = { ids, from: where(ids), drag: frames.drag(w, 0.5, 0.5) };
	};
	const follow = () => {
		const { ids, from, drag } = g, now = where(ids);
		const past = (d) => Math.sign(d) * Math.max(0, Math.abs(d) - SLOP);
		drag.to(now.x - from.x, now.y - from.y, past(now.w - from.w), past(now.h - from.h));
	};
	const release = () => { g?.drag.end(); g = null; };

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
			release();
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
		if (g?.ids.includes(e.pointerId)) release();
		if (fingers.size || !wl()) return;
		if (tap && most === 3 && e.timeStamp - since < TAP_MS) {
			const w = on ?? front();
			if (w) wl().engine.close(w.conn, w.surface);
		}
	};
	// (Fingers whose release went elsewhere.)
	const lost = () => { fingers.clear(); release(); };
	const all = { pointerdown: down, pointermove: move, pointerup: up, pointercancel: up, blur: lost };
	for (const [type, f] of Object.entries(all)) addEventListener(type, f);
	return () => { for (const [type, f] of Object.entries(all)) removeEventListener(type, f); };
}
