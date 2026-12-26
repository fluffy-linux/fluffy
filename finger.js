// What a finger can't do on a desktop made for a mouse (windows.js; the
// user, 2026-12-22: "We would still have to solve right click"): held
// still for HOLD ms, it is the right button, pressed and let go there, and
// the phone shakes once.  Only in a window that fills the screen, a whole
// desktop in its own compositor.  Other apps know fingers themselves.
//
// The app hears nothing more of that finger until it lifts: its touch is
// cancelled, so that it is no left click as well.

// GTK has a long press of its own, of 500 ms: earlier than that.
const HOLD = 450;
// How far a finger that is held still may stray.
const STILL = 10;
const RIGHT = 0x111;

// finger(engine, desktop): engine's (wland's) touches watched from now on;
// desktop(conn, surface): is that one of a window that fills the screen?
export function finger(engine, desktop) {
	const { touchDown, touchMotion, touchUp, touchFrame, touchCancel, pointerEnter, pointerButton, pointerLeave } = engine;
	const down = new Set();
	// The one that may become a right click; and the one that was.
	let held = null, timer = 0, taken = null;
	const name = (conn, id) => `${conn} ${id}`;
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
		if (!down.size && desktop(conn, surface)) {
			held = { conn, surface, id, x, y, time };
			timer = setTimeout(click, HOLD);
		}
		down.add(name(conn, id));
		touchDown(conn, time, surface, id, x, y);
	};
	engine.touchMotion = (conn, time, id, x, y) => {
		if (taken === name(conn, id)) return;
		if (held && Math.hypot(x - held.x, y - held.y) > STILL) forget();
		touchMotion(conn, time, id, x, y);
	};
	engine.touchUp = (conn, time, id) => {
		forget();
		down.delete(name(conn, id));
		if (taken === name(conn, id)) {
			taken = null;
			pointerLeave(conn);
		} else touchUp(conn, time, id);
	};
	engine.touchFrame = (conn) => { if (!taken?.startsWith(`${conn} `)) touchFrame(conn); };
	engine.touchCancel = (conn) => {
		forget();
		for (const n of down) if (n.startsWith(`${conn} `)) down.delete(n);
		if (taken?.startsWith(`${conn} `)) {
			taken = null;
			pointerLeave(conn);
		}
		touchCancel(conn);
	};
}
