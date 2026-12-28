// What a finger can't do on a desktop made for a mouse (windows.js; the
// user, 2026-12-22: "We would still have to solve right click"): held
// still for HOLD ms, it is the right button, pressed and let go there, and
// the phone shakes once.
//
// And two fingers hold the window under them as they hold a picture on a
// phone: each edge goes with the finger that is nearer to it, so that they
// resize it, and move it as far as they go together (the user, 2026-12-28:
// "think of window resizing with two fingers like pinch zoom pan on a
// modern phones picture gallery").  That is the desktop's window manager's
// to do, which knows the window: it gets both fingers as they are, with Alt
// and Super held, by which our xfwm4 knows that they are for it.
//
// Only in a window that fills the screen, a whole desktop in its own
// compositor: other apps know fingers themselves.  An X server knows no
// touch that is called off, only one that ends, which is a click.  So the
// desktop hears of a finger when it is clear that it is a tap or a drag,
// and of others nothing.

// GTK has a long press of its own, of 500 ms: earlier than that.
const HOLD = 450;
// How far a finger that is held still may stray, and how far one of two
// goes before they hold the window.
const STILL = 10;
const RIGHT = 0x111, KEYS = [56, 125]; // (Alt, Super)

// finger(engine, desktop): engine's (wland's) touches watched from now on;
// desktop(conn, surface): is that one of a window that fills the screen?
export function finger(engine, desktop) {
	const { touchDown, touchMotion, touchUp, touchFrame, touchCancel, pointerEnter, pointerButton, pointerLeave } = engine;
	// The app that a mouse's pointer is in, if there is one, too: a finger
	// that has clicked leaves it there.
	let mouse = 0;
	engine.pointerEnter = (conn, ...at) => { mouse = conn; pointerEnter(conn, ...at); };
	engine.pointerLeave = (conn) => { if (mouse === conn) mouse = 0; pointerLeave(conn); };

	// The fingers on a desktop, from the first one down until the last is
	// up, and what they do: "wait" (not clear yet), "touch" (the desktop has
	// the first one), "click" (the right button's), "two" (they may hold a
	// window), "held" (they do), "over".  Each finger: where it began, and
	// where it is.
	let all = null;
	const mine = (conn, id) => all?.conn === conn ? all.fingers.find((f) => f.id === id && !f.up) : undefined;
	const moved = ({ from, at }) => Math.hypot(at.x - from.x, at.y - from.y) >= STILL;
	const pass = () => {
		const { conn, surface, fingers: [f] } = all;
		clearTimeout(all.timer);
		all.does = "touch";
		touchDown(conn, f.time, surface, f.id, f.from.x, f.from.y);
		touchFrame(conn);
	};
	const click = () => {
		const { conn, surface, fingers: [{ from, time }] } = all;
		all.does = "click";
		pointerEnter(conn, surface, from.x, from.y);
		pointerButton(conn, time + HOLD, RIGHT, true);
		pointerButton(conn, time + HOLD, RIGHT, false);
		navigator.vibrate?.(20);
	};
	const hold = (time, f) => {
		const { conn, surface, fingers } = all;
		if (all.does === "two") {
			if (!moved(f)) return;
			all.does = "held";
			for (const k of KEYS) engine.key(conn, time, k, true);
			for (const { id, from } of fingers.slice(0, 2)) touchDown(conn, time, surface, id, from.x, from.y);
		}
		touchMotion(conn, time, f.id, f.at.x, f.at.y);
		touchFrame(conn);
	};
	const letGo = (time) => {
		const { conn, fingers } = all;
		for (const { id } of fingers.slice(0, 2)) touchUp(conn, time, id);
		touchFrame(conn);
		for (const k of KEYS.toReversed()) engine.key(conn, time, k, false);
	};
	const over = () => {
		if (all.does === "click" && mouse !== all.conn) pointerLeave(all.conn);
		all = null;
	};

	// (The first finger, says the browser, and here are some still down:
	// their end was lost.)
	addEventListener("pointerdown", (e) => {
		if (all && e.pointerType === "touch" && e.isPrimary) engine.touchCancel(all.conn);
	}, true);
	engine.touchDown = (conn, time, surface, id, x, y) => {
		const f = { id, time, from: { x, y }, at: { x, y } };
		if (all?.conn === conn) {
			if (all.does === "wait" && all.surface === surface) {
				clearTimeout(all.timer);
				all.does = "two";
				all.fingers[0].from = all.fingers[0].at;
			}
			all.fingers.push(f);
		} else if (all || !desktop(conn, surface)) touchDown(conn, time, surface, id, x, y);
		else all = { conn, surface, does: "wait", fingers: [f], timer: setTimeout(click, HOLD) };
	};
	engine.touchMotion = (conn, time, id, x, y) => {
		const f = mine(conn, id), n = f && all.fingers.indexOf(f);
		if (!f) return void touchMotion(conn, time, id, x, y);
		f.at = { x, y };
		if (all.does === "wait" && moved(f)) pass();
		if (all.does === "touch" && n === 0) touchMotion(conn, time, id, x, y);
		else if ((all.does === "two" || all.does === "held") && n < 2) hold(time, f);
	};
	engine.touchUp = (conn, time, id) => {
		const f = mine(conn, id), n = f && all.fingers.indexOf(f);
		if (!f) return void touchUp(conn, time, id);
		f.up = true;
		if (all.does === "wait") pass();
		if (all.does === "touch" && n === 0) touchUp(conn, time, id);
		else if (all.does === "held" && n < 2) letGo(time);
		if (all.fingers.every((g) => g.up)) return void over();
		if (all.does === "touch" ? n === 0 : all.does !== "click" && n < 2) all.does = "over";
	};
	// (A frame of the desktop's own touch, or of another app's.)
	engine.touchFrame = (conn) => { if (all?.conn !== conn || all.does === "touch") touchFrame(conn); };
	engine.touchCancel = (conn) => {
		if (all?.conn === conn) {
			clearTimeout(all.timer);
			if (all.does === "held") letGo(performance.now() >>> 0);
			over();
		}
		touchCancel(conn);
	};
}
