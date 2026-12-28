// What a finger can't do on a desktop made for a mouse (windows.js; the
// user, 2026-12-22: "We would still have to solve right click"): held
// still for HOLD ms, it is the right button, pressed and let go there, and
// the phone shakes once.  Only in a window that fills the screen, a whole
// desktop in its own compositor.  Other apps know fingers themselves.
//
// The app hears nothing more of that finger until it lifts: its touch is
// cancelled, so that it is no left click as well.
//
// And two fingers that move apart, or together, resize the window under
// them by as much (the user, 2026-12-26: "resizing a window takes pinpoint
// precision"): the lower right one is the right button with Alt held, by
// which a desktop's window manager resizes from anywhere in a window, at
// the corner or side that is nearest.

// GTK has a long press of its own, of 500 ms: earlier than that.
const HOLD = 450;
// How far a finger that is held still may stray.
const STILL = 10;
const RIGHT = 0x111, ALT = 56;
// How much nearer or farther two fingers get before they are a pinch.
const PINCH = 14;

// finger(engine, desktop): engine's (wland's) touches watched from now on;
// desktop(conn, surface): is that one of a window that fills the screen?
export function finger(engine, desktop) {
	const { touchDown, touchMotion, touchUp, touchFrame, touchCancel, pointerEnter, pointerMotion, pointerButton, pointerLeave } = engine;
	// The app that a mouse's pointer is in, if there is one, too: a finger
	// that has clicked leaves it there.
	let mouse = 0;
	engine.pointerEnter = (conn, ...at) => { mouse = conn; pointerEnter(conn, ...at); };
	engine.pointerLeave = (conn) => { if (mouse === conn) mouse = 0; pointerLeave(conn); };
	const leave = (conn) => { if (mouse !== conn) pointerLeave(conn); };
	// The fingers down, by name: where each began, and where it is.
	const down = new Map();
	// The one that may become a right click; and the one that was.
	let held = null, timer = 0, taken = null;
	const name = (conn, id) => `${conn} ${id}`;
	// Two fingers on a desktop: a, the lower right one, and b; on, once
	// they are a pinch.  Theirs until both have lifted.
	let two = null;
	const apart = (a, b, k) => Math.hypot(a[k].x - b[k].x, a[k].y - b[k].y);
	const pinch = (time) => {
		const { conn, surface, a, b } = two;
		if (!two.on) {
			if (Math.abs(apart(a, b, "at") - apart(a, b, "from")) < PINCH) return;
			two.on = true;
			pointerEnter(conn, surface, a.from.x, a.from.y);
			engine.key(conn, time, ALT, true);
			pointerButton(conn, time, RIGHT, true);
		}
		pointerMotion(conn, time, a.at.x - (b.at.x - b.from.x), a.at.y - (b.at.y - b.from.y));
	};
	const unpinch = (time) => {
		if (!two?.on) return;
		two.on = false;
		pointerButton(two.conn, time, RIGHT, false);
		engine.key(two.conn, time, ALT, false);
		leave(two.conn);
	};
	const forget = () => {
		clearTimeout(timer);
		held = null;
	};
	const click = () => {
		const { conn, surface, id, x, y, time } = held;
		taken = name(conn, id);
		held = null;
		touchCancel(conn);
		pointerEnter(conn, surface, x, y);
		pointerButton(conn, time + HOLD, RIGHT, true);
		pointerButton(conn, time + HOLD, RIGHT, false);
		navigator.vibrate?.(20);
	};
	engine.touchDown = (conn, time, surface, id, x, y) => {
		forget();
		const f = { conn, surface, from: { x, y }, at: { x, y } }, [first] = down.values();
		down.set(name(conn, id), f);
		if (two) return;
		if (down.size === 2 && !taken && first.conn === conn && first.surface === surface && desktop(conn, surface)) {
			touchCancel(conn);
			first.from = first.at;
			const [b, a] = [first, f].sort((p, q) => p.at.x + p.at.y - q.at.x - q.at.y);
			two = { conn, surface, a, b, on: false };
			return;
		}
		if (down.size === 1 && desktop(conn, surface)) {
			held = { conn, surface, id, x, y, time };
			timer = setTimeout(click, HOLD);
		}
		touchDown(conn, time, surface, id, x, y);
	};
	engine.touchMotion = (conn, time, id, x, y) => {
		if (taken === name(conn, id)) return;
		const f = down.get(name(conn, id));
		if (f) f.at = { x, y };
		if (two) return void ((f === two.a || f === two.b) && down.size === 2 && pinch(time));
		if (held && Math.hypot(x - held.x, y - held.y) > STILL) forget();
		touchMotion(conn, time, id, x, y);
	};
	engine.touchUp = (conn, time, id) => {
		forget();
		down.delete(name(conn, id));
		if (two) {
			unpinch(time);
			if (!down.size) two = null;
		} else if (taken === name(conn, id)) {
			taken = null;
			leave(conn);
		} else touchUp(conn, time, id);
	};
	engine.touchFrame = (conn) => { if (two?.conn !== conn && !taken?.startsWith(`${conn} `)) touchFrame(conn); };
	engine.touchCancel = (conn) => {
		forget();
		for (const n of [...down.keys()]) if (n.startsWith(`${conn} `)) down.delete(n);
		if (two?.conn === conn) {
			unpinch(performance.now() >>> 0);
			two = null;
		}
		if (taken?.startsWith(`${conn} `)) {
			taken = null;
			leave(conn);
		}
		touchCancel(conn);
	};
}
