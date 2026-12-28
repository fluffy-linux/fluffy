// The icons over the windows and the console (windows.js; the user,
// 2026-12-23: "Let's minimize Samsung style on mobile.  Let's keep the power
// button focused on machine state management"): each a circle, dragged where
// it is out of the way, and tapped.

// A circle's width (index.html's .bubble), and its room with the gap to the
// next.
const SIZE = 48, ROOM = 56;
// A press that goes this far drags.
const SLOP = 8;

// bubbles(layer, bar): the icons in layer, whose right edge has a scroll bar
// of bar pixels.
export function bubbles(layer, bar) {
	// A place's name -> where it is; and an icon's key -> it.
	const spots = new Map(), icons = new Map();

	// (Down the right edge, below the power button; x is from the right, so
	// that it stays there in a layer that grows.)
	const spot = (key) => {
		if (!spots.has(key)) {
			const taken = [...spots.values()].map((s) => s.y);
			let y = 88;
			while (taken.includes(y)) y += ROOM;
			spots.set(key, { x: ROOM - SIZE + bar, y });
		}
		return spots.get(key);
	};
	// (CSS keeps it in a layer that shrinks.)
	const put = (b, { x, y }) => {
		b.style.right = `clamp(0px, ${x}px, 100% - ${SIZE}px)`;
		b.style.top = `clamp(0px, ${y}px, 100% - ${SIZE}px)`;
	};
	const make = ({ place, name, icon, act }) => {
		const b = document.createElement("button");
		b.type = "button";
		b.className = "bubble";
		if (icon) b.innerHTML = icon;
		else b.textContent = [...name][0].toUpperCase();
		b.title = name;
		let from = null, moved = false;
		b.addEventListener("pointerdown", (e) => {
			from = { x: e.clientX - b.offsetLeft, y: e.clientY - b.offsetTop, x0: e.clientX, y0: e.clientY };
			moved = false;
			b.setPointerCapture(e.pointerId);
		});
		b.addEventListener("pointermove", (e) => {
			if (!from || !(moved ||= Math.hypot(e.clientX - from.x0, e.clientY - from.y0) > SLOP)) return;
			const at = { x: layer.clientWidth - SIZE - (e.clientX - from.x), y: e.clientY - from.y };
			spots.set(place, at);
			put(b, at);
		});
		b.addEventListener("lostpointercapture", () => { from = null; });
		b.addEventListener("click", () => { if (!moved) act(); });
		// (The browser's focus stays where it is, but for act.)
		b.addEventListener("mousedown", (e) => e.preventDefault());
		put(b, spot(place));
		layer.append(b);
		return b;
	};

	return {
		// The place with this name, where its icon is or will be.
		at(place) {
			const { x, y } = spot(place);
			return { left: layer.clientWidth - SIZE - x, top: y, width: SIZE, height: SIZE };
		},
		// The icons now: each { key, place, name, icon, act }, without an icon
		// its name's initial.  Of the places, those that places has are kept.
		sync(all, places) {
			for (const [key, b] of icons) if (!all.some((i) => i.key === key)) { b.remove(); icons.delete(key); }
			for (const place of spots.keys()) if (!places.includes(place)) spots.delete(place);
			for (const i of all) if (!icons.has(i.key)) icons.set(i.key, make(i));
		},
	};
}
